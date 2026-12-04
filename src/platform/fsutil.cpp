#include "platform/fsutil.hpp"

#if defined(_MSC_VER)
#pragma warning(disable : 4996) // _wgetenv 的只读使用
#endif

#include "base/fs.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>

#include <random>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <vector>
#endif

namespace pi::platform {

#if defined(_WIN32)

std::filesystem::path home_dir() {
  if (const wchar_t* profile = ::_wgetenv(L"USERPROFILE"); profile != nullptr && *profile != L'\0') {
    return std::filesystem::path{profile};
  }
  const wchar_t* drive = ::_wgetenv(L"HOMEDRIVE");
  const wchar_t* path = ::_wgetenv(L"HOMEPATH");
  if (drive != nullptr && path != nullptr) {
    return std::filesystem::path{std::wstring{drive} + path};
  }
  return {};
}

std::string sanitize_filename(std::string_view utf8) {
  static constexpr std::string_view kInvalid = "<>:\"/\\|?*";
  std::string out;
  out.reserve(utf8.size());
  for (const char ch : utf8) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x20 || kInvalid.find(ch) != std::string_view::npos) {
      out.push_back('-');
    } else {
      out.push_back(ch);
    }
  }
  while (!out.empty() && (out.back() == '.' || out.back() == ' ')) {
    out.pop_back();
  }
  if (out.empty()) {
    return "_";
  }
  // 保留设备名：无论扩展名，CON.txt 也非法。
  std::string upper = out;
  for (char& ch : upper) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  const std::string_view stem = upper.substr(0, upper.find('.'));
  static constexpr std::string_view kReserved[] = {
      "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5",
      "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5",
      "LPT6", "LPT7", "LPT8", "LPT9"};
  for (const auto name : kReserved) {
    if (stem == name) {
      return "_" + out;
    }
  }
  return out;
}

Result<std::filesystem::path> make_temp_file(std::string_view prefix) {
  std::error_code ec;
  const std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
  if (ec) {
    return fail("无法定位临时目录: " + ec.message());
  }
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  for (int attempt = 0; attempt < 64; ++attempt) {
    const auto suffix = static_cast<unsigned long long>(rng() & 0xFFFFFFFFULL);
    char hex[9] = {};
    std::snprintf(hex, sizeof(hex), "%08llx", suffix);
    const std::filesystem::path candidate = dir / (std::string{prefix} + hex + ".tmp");
    const HANDLE handle =
        ::CreateFileW(candidate.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
      ::CloseHandle(handle);
      return candidate;
    }
    if (::GetLastError() != ERROR_FILE_EXISTS && ::GetLastError() != ERROR_ALREADY_EXISTS) {
      return fail("无法创建临时文件: " + std::to_string(::GetLastError()));
    }
  }
  return fail("无法创建唯一临时文件");
}

Result<void> atomic_write(const std::filesystem::path& target, std::string_view bytes,
                          unsigned /*mode*/) {
  std::filesystem::path temp = target;
  temp += ".tmp.";
  temp += std::to_wstring(::GetCurrentProcessId());

  const HANDLE handle = ::CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return fail("无法创建临时文件: " + std::to_string(::GetLastError()));
  }
  std::size_t offset = 0;
  bool ok = true;
  while (offset < bytes.size()) {
    const DWORD chunk = static_cast<DWORD>(
        std::min<std::size_t>(bytes.size() - offset, 1U << 20));
    DWORD written = 0;
    if (::WriteFile(handle, bytes.data() + offset, chunk, &written, nullptr) == 0 || written == 0) {
      ok = false;
      break;
    }
    offset += written;
  }
  if (ok && ::FlushFileBuffers(handle) == 0) {
    ok = false;
  }
  ::CloseHandle(handle);
  if (!ok) {
    ::DeleteFileW(temp.c_str());
    return fail("写入临时文件失败");
  }

  // 目标被占用时 MoveFileEx 会失败；短暂退避后重试，最后用 ReplaceFile 兜底。
  for (int attempt = 0; attempt < 5; ++attempt) {
    if (::MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0) {
      return {};
    }
    ::Sleep(static_cast<DWORD>(20 * (attempt + 1)));
  }
  if (::ReplaceFileW(target.c_str(), temp.c_str(), nullptr, 0, nullptr, nullptr) != 0) {
    return {};
  }
  const DWORD last_error = ::GetLastError();
  ::DeleteFileW(temp.c_str());
  return fail("替换目标文件失败: " + std::to_string(last_error));
}

Result<void> write_confined(const std::filesystem::path& target, std::string_view bytes,
                            const std::filesystem::path& root) {
  std::error_code ec;
  std::filesystem::path root_abs = std::filesystem::weakly_canonical(root, ec);
  if (ec) {
    root_abs = std::filesystem::absolute(root, ec);
    if (ec) {
      return fail("无法解析工作区路径: " + pi::fs::to_utf8(root));
    }
  }
  std::filesystem::path target_abs = std::filesystem::weakly_canonical(target, ec);
  if (ec) {
    target_abs = std::filesystem::absolute(target, ec);
    if (ec) {
      return fail("无法解析写入路径: " + pi::fs::to_utf8(target));
    }
  }

  std::string root_text = pi::fs::to_utf8(root_abs);
  std::string target_text = pi::fs::to_utf8(target_abs);
  std::replace(root_text.begin(), root_text.end(), '\\', '/');
  std::replace(target_text.begin(), target_text.end(), '\\', '/');
  std::transform(root_text.begin(), root_text.end(), root_text.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  std::transform(target_text.begin(), target_text.end(), target_text.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  const bool inside =
      target_text.size() > root_text.size() && target_text.starts_with(root_text) &&
      (target_text[root_text.size()] == '/' || root_text.ends_with('/'));
  if (!inside) {
    return fail("sandbox: 路径不在工作区内: " + pi::fs::to_utf8(target));
  }

  if (target_abs.has_parent_path()) {
    std::filesystem::create_directories(target_abs.parent_path(), ec);
    if (ec) {
      return fail("无法创建目录 " + pi::fs::to_utf8(target_abs.parent_path()) + ": " +
                  ec.message());
    }
  }
  return atomic_write(target_abs, bytes, 0644);
}

Result<void> restrict_permissions(const std::filesystem::path& /*target*/, unsigned /*mode*/) {
  // Windows 没有 chmod 语义；同机其他用户是否可读由父目录 ACL 决定，P2 用 DPAPI 或
  // 显式 ACL 收紧。
  return {};
}

#else

std::filesystem::path home_dir() {
  if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
    return std::filesystem::path{home};
  }
  return {};
}

std::string sanitize_filename(std::string_view utf8) { return std::string{utf8}; }

Result<std::filesystem::path> make_temp_file(std::string_view prefix) {
  std::error_code ec;
  const std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
  if (ec) {
    return fail("无法定位临时目录: " + ec.message());
  }
  std::string pattern = pi::fs::to_utf8(dir / (std::string{prefix} + "XXXXXX"));
  std::vector<char> buffer(pattern.begin(), pattern.end());
  buffer.push_back('\0');
  const int fd = ::mkstemp(buffer.data());
  if (fd < 0) {
    return fail("无法创建临时文件: " + std::string{std::strerror(errno)});
  }
  ::close(fd);
  return std::filesystem::path{buffer.data()};
}

Result<void> atomic_write(const std::filesystem::path& target, std::string_view bytes,
                          unsigned mode) {
  std::filesystem::path temp = target;
  temp += ".tmp.";
  temp += std::to_string(::getpid());

  const std::string temp_text = pi::fs::to_utf8(temp);
  const int fd = ::open(temp_text.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
  if (fd < 0) {
    return fail("无法创建临时文件: " + std::string{std::strerror(errno)});
  }
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const ssize_t written = ::write(fd, bytes.data() + offset, bytes.size() - offset);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      const std::string message = std::string{"写入临时文件失败: "} + std::strerror(errno);
      ::close(fd);
      ::unlink(temp_text.c_str());
      return fail(message);
    }
    offset += static_cast<std::size_t>(written);
  }
  if (::fsync(fd) != 0) {
    const std::string message = std::string{"同步临时文件失败: "} + std::strerror(errno);
    ::close(fd);
    ::unlink(temp_text.c_str());
    return fail(message);
  }
  if (::close(fd) != 0) {
    const std::string message = std::string{"关闭临时文件失败: "} + std::strerror(errno);
    ::unlink(temp_text.c_str());
    return fail(message);
  }

  std::error_code ec;
  std::filesystem::rename(temp, target, ec);
  if (ec) {
    std::filesystem::remove(temp, ec);
    return fail("替换目标文件失败: " + ec.message());
  }
  return {};
}

Result<void> write_confined(const std::filesystem::path& target, std::string_view bytes,
                            const std::filesystem::path& root) {
  std::error_code ec;
  std::filesystem::path root_abs = std::filesystem::weakly_canonical(root, ec);
  if (ec) {
    root_abs = std::filesystem::absolute(root, ec);
    if (ec) {
      return fail("无法解析工作区路径: " + pi::fs::to_utf8(root));
    }
  }
  std::filesystem::path target_abs = std::filesystem::weakly_canonical(target, ec);
  if (ec) {
    target_abs = std::filesystem::absolute(target);
  }
  const std::filesystem::path relative = target_abs.lexically_relative(root_abs);
  if (relative.empty() || relative == "." || relative.is_absolute() ||
      *relative.begin() == "..") {
    return fail("sandbox: 路径不在工作区内: " + pi::fs::to_utf8(target));
  }

  int dir_fd = ::open(root_abs.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dir_fd < 0) {
    return fail("无法打开工作区目录: " + pi::fs::to_utf8(root_abs) + ": " +
                std::strerror(errno));
  }

  Result<void> outcome;
  auto close_dir = [&] {
    if (dir_fd >= 0) {
      ::close(dir_fd);
      dir_fd = -1;
    }
  };
  for (auto it = relative.begin(); it != relative.end(); ++it) {
    const std::string name = pi::fs::to_string(*it);
    if (name.empty() || name == ".") {
      continue;
    }
    if (name == "..") {
      outcome = fail("sandbox: 路径包含 ..: " + pi::fs::to_utf8(target));
      break;
    }
    const bool last = std::next(it) == relative.end();
    if (!last) {
      int next_fd = ::openat(dir_fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (next_fd < 0 && errno == ENOENT) {
        if (::mkdirat(dir_fd, name.c_str(), 0755) != 0 && errno != EEXIST) {
          outcome = fail("无法创建目录 " + name + ": " + std::strerror(errno));
          break;
        }
        next_fd =
            ::openat(dir_fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      }
      if (next_fd < 0) {
        outcome = fail("sandbox: 拒绝进入非目录/符号链接 " + name + ": " + std::strerror(errno));
        break;
      }
      ::close(dir_fd);
      dir_fd = next_fd;
      continue;
    }

    int file_fd =
        ::openat(dir_fd, name.c_str(), O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (file_fd < 0) {
      outcome = fail("无法写入文件 " + pi::fs::to_utf8(target) + ": " + std::strerror(errno));
      break;
    }
    if (::ftruncate(file_fd, 0) != 0) {
      outcome = fail("无法截断文件 " + pi::fs::to_utf8(target) + ": " + std::strerror(errno));
    } else {
      std::size_t offset = 0;
      while (offset < bytes.size()) {
        const ssize_t written = ::write(file_fd, bytes.data() + offset, bytes.size() - offset);
        if (written < 0) {
          if (errno == EINTR) {
            continue;
          }
          outcome = fail(std::string{"写入失败: "} + std::strerror(errno));
          break;
        }
        offset += static_cast<std::size_t>(written);
      }
    }
    if (::close(file_fd) != 0 && outcome) {
      outcome = fail("关闭文件失败: " + pi::fs::to_utf8(target) + ": " + std::strerror(errno));
    }
    break;
  }
  close_dir();
  return outcome;
}

Result<void> restrict_permissions(const std::filesystem::path& target, unsigned mode) {
  if (::chmod(target.c_str(), static_cast<mode_t>(mode)) != 0) {
    return fail("无法设置文件权限 " + pi::fs::to_utf8(target) + ": " + std::strerror(errno));
  }
  return {};
}

#endif

bool path_is_within(const std::filesystem::path& root, const std::filesystem::path& path) {
  if (root.empty()) {
    return false;
  }
#if defined(_WIN32) || defined(__APPLE__)
  std::string root_text = pi::fs::to_generic_utf8(root);
  std::string path_text = pi::fs::to_generic_utf8(path);
  std::transform(root_text.begin(), root_text.end(), root_text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  std::transform(path_text.begin(), path_text.end(), path_text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  while (root_text.size() > 1 && root_text.back() == '/') {
    root_text.pop_back();
  }
  if (path_text == root_text) {
    return true;
  }
  return path_text.size() > root_text.size() && path_text.starts_with(root_text) &&
         path_text[root_text.size()] == '/';
#else
  auto root_it = root.begin();
  auto path_it = path.begin();
  for (; root_it != root.end(); ++root_it, ++path_it) {
    if (path_it == path.end() || *root_it != *path_it) {
      return false;
    }
  }
  return true;
#endif
}

} // namespace pi::platform
