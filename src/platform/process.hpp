#pragma once

// 进程与环境相关的平台边界。
//
// 这里是 Windows 移植时唯一允许出现 fork/exec/句柄/环境块差异的地方；
// 业务模块只调用本接口。POSIX 实现与旧 base/child_process.hpp 等价。

#include <optional>
#include <string>
#include <string_view>

namespace pi::platform {

// fork 后、exec 前的 fd 卫生：只保留 stdin/stdout/stderr。
//
// POSIX：关闭 3..max（Linux 优先 close_range，其余逐个 close；
// macOS 新 SDK 不再导出 closefrom，因此也走逐个 close）。
// Windows：CreateProcess 默认不继承句柄，P1 由 ChildProcess 统一管理，
//          这里保留为空实现。
void close_inherited_fds();

// 清除可能携带凭据的环境变量（*API_KEY* / *TOKEN* / *SECRET* 等）。
void scrub_sensitive_env();

// 写子进程管道时避免 SIGPIPE 终止进程（POSIX）；Windows 无此信号。
void ignore_broken_pipe();

[[nodiscard]] int process_id();

// 挂起当前进程（TUI 的 Ctrl-Z）。POSIX 发 SIGTSTP；Windows 控制台没有
// 作业控制，退化为无操作。
void suspend_self();

[[nodiscard]] std::optional<std::string> get_env(std::string_view name);
void set_env(std::string_view name, std::string_view value);
void unset_env(std::string_view name);

// 交互式读取密码（不回显）。POSIX 用 getpass；Windows 用 _getwch 手动回显控制。
// 读不到（EOF/非交互）时返回空串。
[[nodiscard]] std::string read_password(std::string_view prompt);

// 执行 shell 命令并捕获 stdout（models.json 的 `!command` 凭证代理等）。
// POSIX 走 popen；Windows 走 _popen（cmd.exe /c）。失败返回 nullopt。
[[nodiscard]] std::optional<std::string> capture_command(std::string_view command);

} // namespace pi::platform
