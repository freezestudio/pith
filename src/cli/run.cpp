#include "cli/run.hpp"

#include "agent/event_json.hpp"
#include "agent/loop.hpp"
#include "cli/paths.hpp"
#include "cli/runtime.hpp"
#include "provider/provider.hpp"
#include "rpc/run.hpp"
#include "session/store.hpp"
#include "tui/run.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <unistd.h>

namespace pi::cli {

namespace {

std::atomic<pi::agent::AgentLoop*> g_active_loop{nullptr};

void on_sigint(int) {
  if (auto* loop = g_active_loop.load(std::memory_order_relaxed); loop != nullptr) {
    loop->abort();
  }
}

std::string read_stdin() {
  std::string out;
  char buffer[4096];
  std::size_t n = 0;
  while ((n = std::fread(buffer, 1, sizeof(buffer), stdin)) > 0) {
    out.append(buffer, n);
  }
  return out;
}

std::string assistant_text_of(const pi::agent::Json& message) {
  std::string text;
  const auto it = message.find("content");
  if (it == message.end() || !it->is_array()) {
    return text;
  }
  for (const auto& block : *it) {
    if (block.value("type", "") == "text") {
      text += block.value("text", "");
    }
  }
  return text;
}

} // namespace

int run_cli(const Options& options) {
  if (options.help) {
    std::cout << help_text();
    return 0;
  }
  if (options.version) {
    std::cout << "pi_cpp 0.1.0\n";
    return 0;
  }
  if (options.selftest) {
    return run_selftest();
  }
  if (options.mode == "rpc") {
    return rpc::run(options);
  }
  if (options.mode == "tui") {
    return tui::run(options);
  }
  // 无 prompt 且两端都是终端：默认进入交互界面（pi 的默认行为）。
  if (options.mode == "print" && !options.print_forced && options.prompt.empty() &&
      !options.list_sessions && ::isatty(STDIN_FILENO) == 1 && ::isatty(STDOUT_FILENO) == 1) {
    return tui::run(options);
  }

  const std::filesystem::path cwd = options.cwd.empty() ? std::filesystem::current_path()
                                                        : std::filesystem::absolute(options.cwd);

  const std::filesystem::path session_dir =
      options.session_dir.empty() ? default_session_dir() : options.session_dir;

  if (options.list_sessions) {
    for (const auto& path : list_sessions(session_dir, cwd)) {
      std::cout << path.filename().native() << '\n';
    }
    return 0;
  }

  std::string prompt = options.prompt;
  if (prompt.empty() && ::isatty(STDIN_FILENO) == 0) {
    prompt = read_stdin();
  }
  if (prompt.empty()) {
    std::cerr << "pi: 缺少 prompt\n\n" << help_text();
    return 2;
  }

  int exit_code = 0;
  auto runtime = build_runtime(options, exit_code);
  if (!runtime) {
    return exit_code;
  }

  pi::agent::AgentLoop loop(*runtime->provider, *runtime->session, *runtime->tools,
                            runtime->agent_options);

  g_active_loop.store(&loop, std::memory_order_relaxed);
  std::signal(SIGINT, on_sigint);

  std::string final_text;
  const bool json_mode = options.mode == "json";

  const auto on_event = [&](const pi::agent::AgentEvent& event) {
    if (json_mode) {
      std::cout << agent_event_to_json(event).dump() << '\n';
      std::cout.flush();
    }
    if (event.kind == pi::agent::AgentEvent::Kind::MessageEnd &&
        event.message.value("role", "") == "assistant") {
      final_text = assistant_text_of(event.message);
    }
  };

  const auto result = loop.run(prompt, on_event);

  g_active_loop.store(nullptr, std::memory_order_relaxed);
  std::signal(SIGINT, SIG_DFL);

  if (!json_mode) {
    if (final_text.empty()) {
      for (auto it = runtime->session->entries().rbegin(); it != runtime->session->entries().rend();
           ++it) {
        if (it->is_message() && it->message().role() == "assistant") {
          final_text = it->message().text();
          break;
        }
      }
    }
    if (!final_text.empty()) {
      std::cout << final_text << '\n';
      std::cout.flush();
    }
  }

  if (!result.error.empty()) {
    std::cerr << "pi: " << result.error << '\n';
  }
  if (result.aborted) {
    return 130;
  }
  return result.error.empty() ? 0 : 1;
}

} // namespace pi::cli
