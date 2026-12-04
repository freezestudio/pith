#include "platform/process.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

#if defined(_WIN32)
#include "platform/win32_utf8.hpp"

#include <windows.h>

#include <conio.h>
#include <cstdio>
#include <cwchar>
#else
#include <cstdio>
#include <csignal>
#include <unistd.h>

#if defined(__APPLE__)
// macOS 的 environ 由 libSystem 通过 _NSGetEnviron() 暴露；严格 C++ 模式下
// <unistd.h> 不再声明全局 environ。
#include <crt_externs.h>
#endif

#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

namespace pi::platform {

namespace {

// 环境变量名是否像凭据。只看名字，不看值。
bool is_sensitive_name(std::string_view name) {
  std::string upper{name};
  std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) {
    return static_cast<char>(std::toupper(c));
  });
  return upper.find("API_KEY") != std::string::npos ||
         upper.find("APIKEY") != std::string::npos ||
         upper.find("TOKEN") != std::string::npos ||
         upper.find("SECRET") != std::string::npos ||
         upper.find("PASSWORD") != std::string::npos ||
         upper.find("CREDENTIAL") != std::string::npos ||
         upper.find("PRIVATE_KEY") != std::string::npos ||
         upper == "AWS_ACCESS_KEY_ID";
}

} // namespace

#if !defined(_WIN32)

void close_inherited_fds() {
#if defined(__linux__) && defined(SYS_close_range)
  // Linux >= 5.9；ENOSYS 时继续走逐个 close 的兜底路径。
  if (::syscall(SYS_close_range, 3U, ~0U, 0U) == 0) {
    return;
  }
#endif
  // macOS 新 SDK（Xcode 27 / SDK 27）已不再导出 closefrom，无法继续按
  // 函数声明或弱链接使用；统一走逐个 close。上限与 sysconf 结果取小，
  // 避免异常大的 RLIMIT_NOFILE 让子进程启动变慢。
  long max_fd = ::sysconf(_SC_OPEN_MAX);
  if (max_fd < 0 || max_fd > 65536) {
    max_fd = 65536;
  }
  for (int fd = 3; fd < static_cast<int>(max_fd); ++fd) {
    ::close(fd);
  }
}

void scrub_sensitive_env() {
#if defined(__APPLE__)
  char** env = *_NSGetEnviron();
#else
  char** env = environ;
#endif
  std::size_t count = 0;
  while (env != nullptr && env[count] != nullptr) {
    ++count;
  }
  std::vector<std::string> names;
  names.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const std::string_view entry{env[i]};
    const auto eq = entry.find('=');
    names.emplace_back(entry.substr(0, eq));
  }
  for (const auto& name : names) {
    if (is_sensitive_name(name)) {
      ::unsetenv(name.c_str());
    }
  }
}

void ignore_broken_pipe() { std::signal(SIGPIPE, SIG_IGN); }

void suspend_self() { std::raise(SIGTSTP); }

int process_id() { return static_cast<int>(::getpid()); }

std::optional<std::string> get_env(std::string_view name) {
  const std::string key{name};
  if (const char* value = std::getenv(key.c_str()); value != nullptr) {
    return std::string{value};
  }
  return std::nullopt;
}

void set_env(std::string_view name, std::string_view value) {
  const std::string key{name};
  const std::string text{value};
  ::setenv(key.c_str(), text.c_str(), 1);
}

void unset_env(std::string_view name) {
  const std::string key{name};
  ::unsetenv(key.c_str());
}

std::string read_password(std::string_view prompt) {
  const std::string text{prompt};
  char* input = ::getpass(text.c_str());
  return input == nullptr ? std::string{} : std::string{input};
}

#else // _WIN32

void close_inherited_fds() {
  // CreateProcess 默认 bInheritHandles=FALSE；P1 的 ChildProcess 会显式
  // 标记可继承的管道句柄，因此这里不需要清理。
}

void scrub_sensitive_env() {
  wchar_t* block = ::GetEnvironmentStringsW();
  if (block == nullptr) {
    return;
  }
  std::vector<std::wstring> names;
  for (const wchar_t* entry = block; *entry != L'\0'; entry += std::wcslen(entry) + 1) {
    const std::wstring_view view{entry};
    const auto eq = view.find(L'=');
    // 以 '=' 开头的是盘符当前目录项（=C:=...），跳过。
    if (eq == std::wstring_view::npos || eq == 0) {
      continue;
    }
    names.emplace_back(view.substr(0, eq));
  }
  ::FreeEnvironmentStringsW(block);
  for (const auto& name : names) {
    if (is_sensitive_name(detail::from_wide(name))) {
      ::SetEnvironmentVariableW(name.c_str(), nullptr);
    }
  }
}

void ignore_broken_pipe() {}

void suspend_self() {}

int process_id() { return static_cast<int>(::GetCurrentProcessId()); }

std::optional<std::string> get_env(std::string_view name) {
  const std::wstring key = detail::to_wide(name);
  const DWORD size = ::GetEnvironmentVariableW(key.c_str(), nullptr, 0);
  if (size == 0) {
    return std::nullopt;
  }
  std::wstring buffer(size, L'\0');
  const DWORD written = ::GetEnvironmentVariableW(key.c_str(), buffer.data(), size);
  if (written == 0 || written >= size) {
    return std::nullopt;
  }
  buffer.resize(written);
  return detail::from_wide(buffer);
}

void set_env(std::string_view name, std::string_view value) {
  const std::wstring key = detail::to_wide(name);
  const std::wstring text = detail::to_wide(value);
  ::SetEnvironmentVariableW(key.c_str(), text.c_str());
  // SetEnvironmentVariableW 只更新 Win32 环境块；UCRT 的 getenv 读的是
  // 自己启动时复制的副本，必须同步 _wputenv_s，否则设置后 getenv 看不到。
#ifdef _MSC_VER
  ::_wputenv_s(key.c_str(), text.c_str());
#endif
}

void unset_env(std::string_view name) {
  const std::wstring key = detail::to_wide(name);
  ::SetEnvironmentVariableW(key.c_str(), nullptr);
#ifdef _MSC_VER
  ::_wputenv_s(key.c_str(), L"");
#endif
}

std::string read_password(std::string_view prompt) {
  std::fputs(std::string{prompt}.c_str(), stdout);
  std::fflush(stdout);
  std::wstring buffer;
  for (;;) {
    const wchar_t ch = ::_getwch();
    if (ch == L'\r' || ch == L'\n' || ch == L'\x1a') {
      break;
    }
    if (ch == L'\b') {
      if (!buffer.empty()) {
        buffer.pop_back();
      }
      continue;
    }
    if (ch == L'\x03') {
      buffer.clear();
      break;
    }
    buffer.push_back(ch);
  }
  std::fputc('\n', stdout);
  return detail::from_wide(buffer);
}

#endif

std::optional<std::string> capture_command(std::string_view command) {
  if (command.empty()) {
    return std::nullopt;
  }
  const std::string cmd{command};
#if defined(_WIN32)
  FILE* pipe = ::_popen(cmd.c_str(), "r");
#else
  FILE* pipe = ::popen(cmd.c_str(), "r");
#endif
  if (pipe == nullptr) {
    return std::nullopt;
  }
  std::string output;
  char buffer[512];
  while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
    output += buffer;
  }
#if defined(_WIN32)
  ::_pclose(pipe);
#else
  ::pclose(pipe);
#endif
  return output;
}

} // namespace pi::platform
