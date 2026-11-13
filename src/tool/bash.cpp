#include "tool/bash.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>

namespace pi::tool {

namespace {

constexpr std::size_t kHeadBytes = 32 * 1024;
constexpr std::size_t kTailBytes = 32 * 1024;
constexpr int kDefaultTimeoutSeconds = 120;
constexpr int kMaxTimeoutSeconds = 3600;

struct Captured {
  std::string head;
  std::string tail;
  std::size_t total = 0;

  void append(const char* data, std::size_t size) {
    total += size;
    if (head.size() < kHeadBytes) {
      const std::size_t take = std::min(size, kHeadBytes - head.size());
      head.append(data, take);
      data += take;
      size -= take;
    }
    if (size > 0) {
      tail.append(data, size);
      if (tail.size() > kTailBytes) {
        tail.erase(0, tail.size() - kTailBytes);
      }
    }
  }

  [[nodiscard]] bool truncated() const { return total > kHeadBytes + kTailBytes; }
};

std::filesystem::path make_log_path() {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  static thread_local std::uniform_int_distribution<std::uint32_t> dist{0, 0xFFFFFFFFu};
  char name[40];
  std::snprintf(name, sizeof(name), "pi-bash-%08x.log", dist(rng));
  return std::filesystem::temp_directory_path() / name;
}

} // namespace

std::string_view BashTool::description() const noexcept {
  return "Execute a shell command with /bin/bash -c in the working directory. "
         "Returns combined stdout/stderr. Non-zero exit codes are reported.";
}

agent::Json BashTool::parameters() const {
  return agent::Json::parse(R"json({
    "type": "object",
    "properties": {
      "command": {"type": "string", "description": "Shell command to execute"},
      "timeout": {"type": "integer", "description": "Timeout in seconds (default 120)"}
    },
    "required": ["command"]
  })json");
}

agent::ToolResult BashTool::execute(const agent::Json& arguments,
                                    const agent::ToolContext& context) {
  const std::string command = arguments.value("command", "");
  if (command.empty()) {
    return agent::ToolResult{"缺少 command 参数", true, agent::Json::object()};
  }

  int timeout_seconds = arguments.value("timeout", kDefaultTimeoutSeconds);
  if (timeout_seconds <= 0) {
    timeout_seconds = kDefaultTimeoutSeconds;
  }
  timeout_seconds = std::min(timeout_seconds, kMaxTimeoutSeconds);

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
    ::execl("/bin/bash", "bash", "-c", command.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }

  ::close(pipe_fds[1]);

  const auto log_path = make_log_path();
  std::ofstream log(log_path, std::ios::binary | std::ios::trunc);

  Captured captured;
  bool timed_out = false;
  bool child_exited = false;
  int status = 0;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds);
  auto last_data = std::chrono::steady_clock::now();

  char buffer[8192];
  while (true) {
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
        if (log) {
          log.write(buffer, n);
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
    if (!timed_out && now >= deadline) {
      timed_out = true;
      ::kill(-pid, SIGKILL);
      ::kill(pid, SIGKILL);
    }
    // 主进程已退出且一段时间没有新数据：后台子进程可能仍持有管道。
    if (child_exited && now - last_data > std::chrono::milliseconds(200)) {
      break;
    }
    if (timed_out && now >= deadline + std::chrono::seconds(2)) {
      break;
    }
  }

  ::close(pipe_fds[0]);
  if (!child_exited) {
    ::waitpid(pid, &status, 0);
  }

  if (log) {
    log.flush();
    log.close();
  }

  std::string output;
  if (captured.truncated()) {
    output = captured.head;
    output += "\n[... 输出已截断，共 " + std::to_string(captured.total) +
              " 字节；完整输出: " + log_path.native() + " ...]\n";
    output += captured.tail;
  } else {
    output = captured.head + captured.tail;
    std::error_code ec;
    std::filesystem::remove(log_path, ec);
  }

  if (output.empty()) {
    output = "(no output)";
  }

  bool is_error = false;
  if (timed_out) {
    output += "\n\nCommand timed out after " + std::to_string(timeout_seconds) + " seconds";
    is_error = true;
  } else if (WIFEXITED(status)) {
    const int code = WEXITSTATUS(status);
    if (code != 0) {
      output += "\n\nCommand exited with code " + std::to_string(code);
      is_error = true;
    }
  } else if (WIFSIGNALED(status)) {
    output += "\n\nCommand terminated by signal " + std::to_string(WTERMSIG(status));
    is_error = true;
  }

  return agent::ToolResult{std::move(output), is_error, agent::Json::object()};
}

} // namespace pi::tool
