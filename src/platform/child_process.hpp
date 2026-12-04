#pragma once

// 子进程抽象：把 fork/exec/pipe/poll/kill 与 CreateProcess/Job Object
// 的差异收敛在 src/platform/ 内。业务模块（bash 工具、插件宿主、MCP）
// 只使用本接口。

#include "base/error.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::platform {

struct SpawnOptions {
  // 可执行文件路径或命令名（会按 PATH/PATHEXT 解析）。
  std::filesystem::path program;
  std::vector<std::string> args;
  std::optional<std::filesystem::path> cwd;
  // true：不创建管道，直接继承父进程 stdio（外部编辑器等交互程序）。
  bool inherit_io = false;
  // true：stderr 合并到 stdout 管道；false：stderr 继承父进程。
  bool merge_stderr = false;
  // 独立进程组（POSIX setsid / Windows CREATE_NEW_PROCESS_GROUP + Job）。
  bool new_process_group = true;
  // 清除可能携带凭据的环境变量（插件宿主 / MCP 用）。
  bool scrub_sensitive_env = false;
  // 覆盖/追加的环境变量，UTF-8。
  std::vector<std::pair<std::string, std::string>> env;
  // Windows：非空时用 AppContainer 启动，并给该目录授予 AppContainer
  // 读写 ACE；工作区外写入由 OS 拒绝。POSIX 忽略（沙箱走 pre_exec）。
  std::optional<std::filesystem::path> sandbox_root;
  // Windows AppContainer 额外只读/可执行目录（插件目录、命令所在目录等）。
  std::vector<std::filesystem::path> read_roots;
  // fork 后、exec 前的钩子（POSIX 沙箱用）；返回错误则子进程以 126 退出。
  // Windows 上沙箱后端不可用，该钩子会被忽略。
  std::function<Result<void>()> pre_exec;
};

class ChildProcess {
public:
  ChildProcess() = default;
  virtual ~ChildProcess() = default;
  ChildProcess(const ChildProcess&) = delete;
  ChildProcess& operator=(const ChildProcess&) = delete;

  // 非阻塞读取 stdout：返回 nullopt 表示超时/暂无数据，0 表示 EOF。
  // timeout_ms < 0 表示一直等到有数据或 EOF。
  [[nodiscard]] virtual std::optional<std::size_t> read_some(char* buffer, std::size_t size,
                                                             int timeout_ms) = 0;

  // 写入子进程 stdin；超时返回 false。
  virtual bool write_all(std::string_view bytes, int timeout_ms = 5000) = 0;

  // 关闭 stdin（EOF）。需要靠 EOF 通知退出的子进程使用。
  virtual void close_stdin() = 0;

  // 已退出时返回退出码；否则 nullopt。
  [[nodiscard]] virtual std::optional<int> try_wait() = 0;

  // 阻塞等待退出并返回退出码；没有退出码（信号终止）时返回 -1。
  virtual int wait() = 0;

  virtual void terminate() = 0;
  virtual void kill_tree() = 0;

  [[nodiscard]] virtual int process_id() const = 0;

  static Result<std::unique_ptr<ChildProcess>> spawn(const SpawnOptions& options);
};

// 默认 shell：POSIX 为 /bin/bash；Windows 优先 pwsh，其次 Windows PowerShell，
// 最后 cmd.exe。args 是执行一段命令前需要的前缀（不含命令本身）。
struct ShellConfig {
  std::filesystem::path program;
  std::vector<std::string> args;
  std::string display_name;
};

[[nodiscard]] ShellConfig default_shell();

// 沙箱内可用的 shell：Windows AppContainer 无法读取 AppData 下的 pwsh，
// 退回 System32 的 Windows PowerShell / cmd；POSIX 等同 default_shell。
[[nodiscard]] ShellConfig sandbox_shell();

// 把一段 shell 命令包装成 SpawnOptions。
[[nodiscard]] SpawnOptions shell_spawn_options(std::string command,
                                               std::optional<std::filesystem::path> cwd = {},
                                               bool merge_stderr = true);

// 给默认 shell 的一个参数加引号（外部编辑器、上传命令等）。
[[nodiscard]] std::string shell_quote(std::string_view text);

// 生成“为后续命令设置环境变量”的前缀，交给默认 shell 执行。
// POSIX: env K='V' ...；PowerShell: $env:K='V'; ...；cmd: set "K=V" && ...
[[nodiscard]] std::string
shell_env_prefix(const std::vector<std::pair<std::string, std::string>>& env);

// 用默认 shell 执行一段命令，并保证命令中的变量在 env 生效后再展开。
// POSIX: env K='V' ... /bin/bash -c 'command'
// PowerShell: $env:K='V'; ...; command
// cmd: set "K=V" && ... && command（%VAR% 预展开限制，扩展默认用 PowerShell）
[[nodiscard]] std::string
shell_env_command(const std::vector<std::pair<std::string, std::string>>& env,
                  std::string_view command);

// 在当前目录执行一段 shell 命令并等待，继承 stdio。返回退出码。
[[nodiscard]] Result<int> run_shell_command(std::string_view command,
                                            bool inherit_io = true);

} // namespace pi::platform
