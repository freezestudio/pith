#include "tool/bash.hpp"

#include "base/child_process.hpp"
#include "tool/fs.hpp"
#include "tool_api/sandbox.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <system_error>

namespace pi::tool {

namespace {

// 内存中保留的尾部；同时覆盖 2000 行与 50 KiB 两个上限。
constexpr std::size_t kRollingBytes = 100 * 1024;
constexpr int kMaxTimeoutSeconds = 2'147'483;

struct Captured {
  std::string tail;
  std::size_t total = 0;
  std::size_t newlines = 0;
  char last = '\0';

  void append(const char* data, std::size_t size) {
    total += size;
    for (std::size_t i = 0; i < size; ++i) {
      if (data[i] == '\n') {
        ++newlines;
      }
    }
    last = data[size - 1];
    tail.append(data, size);
    if (tail.size() > kRollingBytes) {
      tail.erase(0, tail.size() - kRollingBytes);
    }
  }

  [[nodiscard]] std::size_t total_lines() const {
    if (total == 0) {
      return 0;
    }
    return newlines + (last == '\n' ? 0 : 1);
  }
};

std::filesystem::path make_log_path() {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  static thread_local std::uniform_int_distribution<std::uint32_t> dist{0, 0xFFFFFFFFu};
  char name[40];
  std::snprintf(name, sizeof(name), "pith-bash-%08x.log", dist(rng));
  return std::filesystem::temp_directory_path() / name;
}

std::string append_status(std::string text, const std::string& status) {
  if (text.empty()) {
    return status;
  }
  return text + "\n\n" + status;
}

} // namespace

std::string_view BashTool::description() const noexcept {
  return "Execute a bash command in the current working directory. Returns stdout and stderr. "
         "Output is truncated to last 2000 lines or 50KB (whichever is hit first). If truncated, "
         "full output is saved to a temp file. Optionally provide a timeout in seconds.";
}

agent::Json BashTool::parameters() const {
  return agent::Json::parse(R"json({
    "type": "object",
    "properties": {
      "command": {"type": "string", "description": "Shell command to execute"},
      "timeout": {"type": "integer", "description": "Timeout in seconds (optional, no default timeout)"}
    },
    "required": ["command"]
  })json");
}

agent::ToolResult BashTool::execute(const agent::Json& arguments,
                                    const agent::ToolContext& context) {
  return execute_with_updates(arguments, context, {});
}

agent::ToolResult BashTool::execute_with_updates(const agent::Json& arguments,
                                                 const agent::ToolContext& context,
                                                 const agent::ToolUpdateCallback& on_update) {
  const std::string command = arguments.value("command", "");
  if (command.empty()) {
    return agent::ToolResult{"缺少 command 参数", true, agent::Json::object()};
  }

  std::optional<int> timeout_seconds;
  if (const auto it = arguments.find("timeout"); it != arguments.end()) {
    std::int64_t requested = 0;
    try {
      if (!it->is_number_integer()) {
        throw std::runtime_error("not integer");
      }
      requested = it->get<std::int64_t>();
    } catch (const std::exception&) {
      return agent::ToolResult{"Invalid timeout: must be a positive number of seconds", true,
                               agent::Json::object()};
    }
    if (requested <= 0) {
      return agent::ToolResult{"Invalid timeout: must be a positive number of seconds", true,
                               agent::Json::object()};
    }
    if (requested > kMaxTimeoutSeconds) {
      return agent::ToolResult{"Invalid timeout: maximum is " + std::to_string(kMaxTimeoutSeconds) +
                                   " seconds",
                               true, agent::Json::object()};
    }
    timeout_seconds = static_cast<int>(requested);
  }

  const bool sandboxed = tool::sandbox_enabled(context.sandbox);
  const std::string backend =
      sandboxed ? tool::sandbox_backend_name(context.sandbox) : std::string{"none"};
  if (sandboxed && backend == "unavailable") {
    return agent::ToolResult{"工作区沙箱后端不可用（macOS 需要 /usr/bin/sandbox-exec）", true,
                             agent::Json::object()};
  }
  std::filesystem::path sandbox_temp;
  if (sandboxed) {
    auto temp_result = tool::ensure_sandbox_temp_dir(context.sandbox);
    if (!temp_result) {
      return agent::ToolResult{temp_result.error().message, true, agent::Json::object()};
    }
    sandbox_temp = *temp_result;
  }
  const std::string profile =
      sandboxed ? tool::sandbox_exec_profile(context.sandbox) : std::string{};

  int pipe_fds[2];
  if (::pipe(pipe_fds) != 0) {
    return agent::ToolResult{"创建管道失败", true, agent::Json::object()};
  }

  const std::string cwd =
      context.cwd.empty() ? std::filesystem::current_path().native() : context.cwd.native();

  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipe_fds[0]);
    ::close(pipe_fds[1]);
    return agent::ToolResult{"fork 失败", true, agent::Json::object()};
  }

  if (pid == 0) {
    // 子进程：独立进程组，便于超时整组杀掉。
    ::setsid();
    if (::chdir(cwd.c_str()) != 0) {
      _exit(126);
    }
    ::dup2(pipe_fds[1], STDOUT_FILENO);
    ::dup2(pipe_fds[1], STDERR_FILENO);
    ::close(pipe_fds[0]);
    ::close(pipe_fds[1]);
    pi::child_process::close_inherited_fds();
    if (sandboxed && !sandbox_temp.empty()) {
      const std::string tmp = sandbox_temp.native();
      ::setenv("TMPDIR", tmp.c_str(), 1);
      ::setenv("TMP", tmp.c_str(), 1);
      ::setenv("TEMP", tmp.c_str(), 1);
    }
    if (sandboxed && backend == "sandbox-exec") {
      ::execl("/usr/bin/sandbox-exec", "sandbox-exec", "-p", profile.c_str(), "/bin/bash", "-c",
              command.c_str(), static_cast<char*>(nullptr));
      _exit(126);
    }
    if (sandboxed) {
      auto sandbox_result = tool::apply_bash_sandbox(context.sandbox);
      if (!sandbox_result) {
        const std::string message = "sandbox: " + sandbox_result.error().message + "\n";
        const ssize_t ignored = ::write(STDERR_FILENO, message.data(), message.size());
        (void)ignored;
        _exit(126);
      }
    }
    ::execl("/bin/bash", "bash", "-c", command.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }

  ::close(pipe_fds[1]);

  const auto log_path = make_log_path();
  errno = 0;
  std::ofstream log(log_path, std::ios::binary | std::ios::trunc);
  const bool log_ok = static_cast<bool>(log);
  std::string log_error;
  if (!log_ok) {
    log_error = "无法创建完整输出文件 " + log_path.native();
    if (errno != 0) {
      log_error += ": ";
      log_error += std::strerror(errno);
    }
  }

  const auto started_at = std::chrono::steady_clock::now();
  std::optional<std::chrono::steady_clock::time_point> deadline;
  if (timeout_seconds) {
    deadline = started_at + std::chrono::seconds(*timeout_seconds);
  }

  Captured captured;
  bool timed_out = false;
  bool aborted = false;
  bool child_exited = false;
  int status = 0;
  auto last_data = started_at;

  char buffer[8192];
  while (true) {
    if (context.abort != nullptr && context.abort->load() && !aborted) {
      aborted = true;
      ::kill(-pid, SIGKILL);
      ::kill(pid, SIGKILL);
    }

    if (!child_exited) {
      const pid_t waited = ::waitpid(pid, &status, WNOHANG);
      if (waited == pid) {
        child_exited = true;
      }
    }

    pollfd pfd{pipe_fds[0], POLLIN, 0};
    const int ready = ::poll(&pfd, 1, 50);

    if (ready > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
      const ssize_t n = ::read(pipe_fds[0], buffer, sizeof(buffer));
      if (n > 0) {
        captured.append(buffer, static_cast<std::size_t>(n));
        if (log_ok) {
          log.write(buffer, n);
        }
        if (on_update) {
          on_update(std::string_view{buffer, static_cast<std::size_t>(n)});
        }
        last_data = std::chrono::steady_clock::now();
        continue;
      }
      if (n == 0) {
        break; // EOF
      }
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (ready < 0 && errno != EINTR) {
      break;
    }

    const auto now = std::chrono::steady_clock::now();
    if (deadline && !timed_out && now >= *deadline) {
      timed_out = true;
      ::kill(-pid, SIGKILL);
      ::kill(pid, SIGKILL);
    }
    // 主进程已退出且一段时间没有新数据：后台子进程可能仍持有管道。
    if (child_exited && now - last_data > std::chrono::milliseconds(200)) {
      break;
    }
    if (deadline && timed_out && now >= *deadline + std::chrono::seconds(2)) {
      break;
    }
  }

  ::close(pipe_fds[0]);
  if (!child_exited) {
    ::waitpid(pid, &status, 0);
  }

  if (log_ok) {
    log.flush();
    log.close();
  }

  int exit_code = -1;
  bool has_exit_code = false;
  if (WIFEXITED(status)) {
    exit_code = WEXITSTATUS(status);
    has_exit_code = true;
  }

  const auto finished_at = std::chrono::steady_clock::now();
  const double wall_seconds =
      std::chrono::duration_cast<std::chrono::milliseconds>(finished_at - started_at).count() /
      1000.0;

  const TruncatedHead truncation = truncate_tail(captured.tail);
  const bool truncated = captured.total > kRollingBytes || truncation.truncated;

  std::string output;
  if (truncated) {
    output = truncation.content;
    if (log_ok) {
      const std::size_t total_lines = captured.total_lines();
      const std::size_t output_lines = truncation.output_lines;
      const std::size_t start_line =
          total_lines >= output_lines ? total_lines - output_lines + 1 : 1;
      const std::size_t end_line = total_lines;
      if (truncation.last_line_partial) {
        const std::size_t newline = captured.tail.rfind('\n');
        const std::size_t last_line_bytes = newline == std::string::npos
                                                ? captured.tail.size()
                                                : captured.tail.size() - newline - 1;
        output += "\n\n[Showing last " + format_size(truncation.output_bytes) + " of line " +
                  std::to_string(end_line) + " (line is " + format_size(last_line_bytes) +
                  "). Full output: " + log_path.native() + "]";
      } else {
        output += "\n\n[Showing lines " + std::to_string(start_line) + "-" +
                  std::to_string(end_line) + " of " + std::to_string(total_lines);
        if (truncation.truncated_by == "bytes") {
          output += " (" + format_size(kToolOutputMaxBytes) + " limit)";
        }
        output += ". Full output: " + log_path.native() + "]";
      }
    } else {
      output += "\n\n[Output truncated. Full output could not be saved: " + log_error + "]";
    }
  } else {
    output = captured.tail;
    if (log_ok) {
      std::error_code ec;
      std::filesystem::remove(log_path, ec);
    }
  }

  bool is_error = false;
  if (aborted) {
    output = append_status(std::move(output), "Command aborted");
    is_error = true;
  } else if (timed_out) {
    output = append_status(std::move(output), "Command timed out after " +
                                                  std::to_string(*timeout_seconds) + " seconds");
    is_error = true;
  } else if (has_exit_code && exit_code != 0) {
    output =
        append_status(std::move(output), "Command exited with code " + std::to_string(exit_code));
    is_error = true;
  } else if (WIFSIGNALED(status)) {
    output = append_status(std::move(output),
                           "Command terminated by signal " + std::to_string(WTERMSIG(status)));
    is_error = true;
  }

  if (output.empty()) {
    output = "(no output)";
  }

  agent::Json details = agent::Json::object();
  details["exitCode"] = has_exit_code ? agent::Json(exit_code) : agent::Json(nullptr);
  details["wallTimeSeconds"] = wall_seconds;
  if (truncated) {
    agent::Json summary = agent::Json::object();
    summary["truncated"] = true;
    summary["truncatedBy"] = truncation.truncated_by;
    summary["totalLines"] = captured.total_lines();
    summary["totalBytes"] = captured.total;
    summary["outputLines"] = truncation.output_lines;
    summary["outputBytes"] = truncation.output_bytes;
    details["truncation"] = std::move(summary);
    if (log_ok) {
      details["fullOutputPath"] = log_path.native();
    } else {
      details["fullOutputError"] = log_error;
    }
  }

  return agent::ToolResult{std::move(output), is_error, std::move(details)};
}

} // namespace pi::tool
