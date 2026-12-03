#pragma once

// fork 后、exec 前的 fd 卫生：只保留 stdin/stdout/stderr。
//
// 父进程里打开的会话日志、插件/MCP 管道、socket 等默认没有 O_CLOEXEC，
// 会被 exec 继承。workspace 沙箱只限制“按路径打开”，无法阻止子进程通过
// 已继承的 fd 继续写工作区外的文件，因此每个子进程都必须先关掉它们。

#include <unistd.h>

#include <cctype>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

namespace pi::child_process {

inline void close_inherited_fds() {
#if defined(__linux__) && defined(SYS_close_range)
  // Linux >= 5.9；ENOSYS 时继续走逐个 close 的兜底路径。
  if (::syscall(SYS_close_range, 3U, ~0U, 0U) == 0) {
    return;
  }
#endif
#if defined(__APPLE__)
  ::closefrom(3);
  return;
#endif
  long max_fd = ::sysconf(_SC_OPEN_MAX);
  if (max_fd < 0 || max_fd > 65536) {
    max_fd = 65536;
  }
  for (int fd = 3; fd < static_cast<int>(max_fd); ++fd) {
    ::close(fd);
  }
}

// fork 后、exec 前清除可能携带凭据的环境变量。
//
// 插件/MCP server 通常只需要 PATH/HOME 等基础变量；直接继承父进程全部
// 环境会把 DEEPSEEK_API_KEY、GITHUB_TOKEN 等交给第三方代码。需要额外变量
// 的 MCP server 应在配置里用 env 显式声明（在 scrub 之后设置）。
inline void scrub_sensitive_env() {
  std::size_t count = 0;
  while (environ != nullptr && environ[count] != nullptr) {
    ++count;
  }
  std::vector<std::string> names;
  names.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const std::string_view entry{environ[i]};
    const auto eq = entry.find('=');
    names.emplace_back(entry.substr(0, eq));
  }
  for (const auto& name : names) {
    std::string upper = name;
    for (char& c : upper) {
      c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    const bool sensitive =
        upper.find("API_KEY") != std::string::npos || upper.find("APIKEY") != std::string::npos ||
        upper.find("TOKEN") != std::string::npos || upper.find("SECRET") != std::string::npos ||
        upper.find("PASSWORD") != std::string::npos ||
        upper.find("CREDENTIAL") != std::string::npos ||
        upper.find("PRIVATE_KEY") != std::string::npos || upper == "AWS_ACCESS_KEY_ID";
    if (sensitive) {
      ::unsetenv(name.c_str());
    }
  }
}

} // namespace pi::child_process
