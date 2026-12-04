#pragma once

// 动态库加载边界：POSIX dlopen / Windows LoadLibraryExW。
// 业务模块不直接 include dlfcn.h / windows.h。

#include "base/error.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace pi::platform {

class DynamicLibrary {
public:
  DynamicLibrary() = default;
  ~DynamicLibrary();
  DynamicLibrary(DynamicLibrary&& other) noexcept;
  DynamicLibrary& operator=(DynamicLibrary&& other) noexcept;
  DynamicLibrary(const DynamicLibrary&) = delete;
  DynamicLibrary& operator=(const DynamicLibrary&) = delete;

  // Windows 使用受限搜索路径（DLL 所在目录 + 默认目录），避免 PATH 劫持。
  [[nodiscard]] static Result<std::unique_ptr<DynamicLibrary>>
  load(const std::filesystem::path& path);

  // 校验后加载：把 bytes 写到原文件同目录的随机临时文件，再加载该副本，
  // 消除“校验后文件被替换”的窗口；卸载时删除临时文件。
  [[nodiscard]] static Result<std::unique_ptr<DynamicLibrary>>
  load_verified(const std::filesystem::path& original, std::string_view bytes);

  [[nodiscard]] void* symbol(std::string_view name) const;
  [[nodiscard]] std::string last_error() const;

private:
  explicit DynamicLibrary(void* handle) : handle_(handle) {}
  void close();

  void* handle_ = nullptr;
  std::filesystem::path temp_path_;
};

} // namespace pi::platform
