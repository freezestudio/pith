#include "platform/dynlib.hpp"

#include "base/fs.hpp"
#include "platform/fsutil.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <random>
#include <string>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#include <windows.h>

#include <string>
#include "platform/win32_utf8.hpp"
#else
#include <dlfcn.h>
#endif

namespace pi::platform {

DynamicLibrary::~DynamicLibrary() { close(); }

DynamicLibrary::DynamicLibrary(DynamicLibrary&& other) noexcept
    : handle_(other.handle_), temp_path_(std::move(other.temp_path_)) {
  other.handle_ = nullptr;
  other.temp_path_.clear();
}

DynamicLibrary& DynamicLibrary::operator=(DynamicLibrary&& other) noexcept {
  if (this != &other) {
    close();
    handle_ = other.handle_;
    temp_path_ = std::move(other.temp_path_);
    other.handle_ = nullptr;
    other.temp_path_.clear();
  }
  return *this;
}

void DynamicLibrary::close() {
  if (handle_ != nullptr) {
#if defined(_WIN32)
    ::FreeLibrary(static_cast<HMODULE>(handle_));
#else
    ::dlclose(handle_);
#endif
    handle_ = nullptr;
  }
  if (!temp_path_.empty()) {
    // Windows 上必须等 FreeLibrary 之后才能删除被加载的副本。
    std::error_code ec;
    std::filesystem::remove(temp_path_, ec);
    temp_path_.clear();
  }
}

Result<std::unique_ptr<DynamicLibrary>>
DynamicLibrary::load(const std::filesystem::path& path) {
#if defined(_WIN32)
  static bool directories_set = false;
  if (!directories_set) {
    // Windows 10 1803+ / KB2533623：默认不搜索当前目录与 PATH。
    ::SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS |
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    directories_set = true;
  }
  HMODULE module = ::LoadLibraryExW(path.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DEFAULT_DIRS |
                                        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
  if (module == nullptr) {
    // 老系统没有上述 flag 时会返回 ERROR_INVALID_PARAMETER；退化为绝对路径加载。
    module = ::LoadLibraryW(path.c_str());
  }
  if (module == nullptr) {
    return fail("加载动态库失败: " + detail::from_wide(path.wstring()) + " (error " +
                std::to_string(::GetLastError()) + ")");
  }
  return std::unique_ptr<DynamicLibrary>{new DynamicLibrary{module}};
#else
  void* handle = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    const char* error = ::dlerror();
    return fail("加载动态库失败: " + pi::fs::to_utf8(path) + ": " + (error == nullptr ? "unknown" : error));
  }
  return std::unique_ptr<DynamicLibrary>{new DynamicLibrary{handle}};
#endif
}

Result<std::unique_ptr<DynamicLibrary>>
DynamicLibrary::load_verified(const std::filesystem::path& original, std::string_view bytes) {
  if (bytes.empty()) {
    return load(original);
  }
  // 异常退出可能留下 .pith-load-* 副本；只清理 10 分钟前的文件，避免误删
  // 另一个 pith 实例刚创建、尚未加载的副本。
  {
    std::error_code cleanup_ec;
    const auto now = std::filesystem::file_time_type::clock::now();
    for (const auto& entry : std::filesystem::directory_iterator(
             original.parent_path(), std::filesystem::directory_options::skip_permission_denied,
             cleanup_ec)) {
      const std::string name = pi::fs::to_utf8(entry.path().filename());
      if (name.find(".pith-load-") == std::string::npos) {
        continue;
      }
      std::error_code time_ec;
      const auto modified = entry.last_write_time(time_ec);
      if (time_ec || now - modified < std::chrono::minutes(10)) {
        continue;
      }
      std::filesystem::remove(entry.path(), cleanup_ec);
    }
  }
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  std::error_code ec;
  for (int attempt = 0; attempt < 8; ++attempt) {
    char suffix[17];
    std::snprintf(suffix, sizeof(suffix), "%016llx",
                  static_cast<unsigned long long>(rng()));
    std::filesystem::path candidate = original;
    candidate += ".pith-load-";
    candidate += suffix;
    if (std::filesystem::exists(candidate, ec)) {
      continue;
    }
    {
      std::ofstream out(candidate, std::ios::binary | std::ios::trunc);
      if (!out) {
        continue;
      }
      out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      out.flush();
      if (!out) {
        out.close();
        std::filesystem::remove(candidate, ec);
        continue;
      }
    }
    (void)restrict_permissions(candidate, 0600);
    auto loaded = load(candidate);
    if (!loaded) {
      std::filesystem::remove(candidate, ec);
      return fail(loaded.error().message);
    }
    (*loaded)->temp_path_ = candidate;
    return loaded;
  }
  // 插件目录只读时退回系统临时目录；自包含插件仍可加载（同目录依赖 DLL
  // 可能缺失，此时返回加载错误）。
  auto temp = make_temp_file("pith-plugin-");
  if (temp) {
    {
      std::ofstream out(*temp, std::ios::binary | std::ios::trunc);
      if (out) {
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.flush();
      }
    }
    if (std::ifstream check{*temp, std::ios::binary}; check.good()) {
      (void)restrict_permissions(*temp, 0600);
      auto loaded = load(*temp);
      if (loaded) {
        (*loaded)->temp_path_ = *temp;
        return loaded;
      }
    }
    std::filesystem::remove(*temp, ec);
  }
  return fail("无法创建校验后的插件临时副本");
}

void* DynamicLibrary::symbol(std::string_view name) const {
  if (handle_ == nullptr || name.empty()) {
    return nullptr;
  }
#if defined(_WIN32)
  return reinterpret_cast<void*>(
      ::GetProcAddress(static_cast<HMODULE>(handle_), std::string{name}.c_str()));
#else
  return ::dlsym(handle_, std::string{name}.c_str());
#endif
}

std::string DynamicLibrary::last_error() const {
#if defined(_WIN32)
  return std::to_string(::GetLastError());
#else
  const char* error = ::dlerror();
  return error == nullptr ? std::string{"unknown"} : std::string{error};
#endif
}

} // namespace pi::platform
