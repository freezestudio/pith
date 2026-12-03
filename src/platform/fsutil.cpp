#include "platform/fsutil.hpp"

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

#endif

} // namespace pi::platform
