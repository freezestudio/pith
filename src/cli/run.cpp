#include "cli/run.hpp"

#include "agent/loop.hpp"
#include "cli/paths.hpp"
#include "provider/provider.hpp"
#include "session/store.hpp"
#include "tool/builtin.hpp"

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

pi::agent::Json event_to_json(const pi::agent::AgentEvent& event) {
  using Kind = pi::agent::AgentEvent::Kind;
  pi::agent::Json out = pi::agent::Json::object();

  switch (event.kind) {
  case Kind::AgentStart:
    out["type"] = "agent_start";
    break;
  case Kind::TurnStart:
    out["type"] = "turn_start";
    out["turn"] = event.turn;
    break;
  case Kind::MessageStart:
    out["type"] = "message_start";
    out["message"] = event.message;
    break;
  case Kind::MessageDelta: {
    out["type"] = "message_update";
    pi::agent::Json delta = pi::agent::Json::object();
    if (event.channel == "text") {
      delta["type"] = "text_delta";
      delta["text"] = event.text;
    } else if (event.channel == "thinking") {
      delta["type"] = "thinking_delta";
      delta["text"] = event.text;
    } else {
      delta["type"] = "tool_call_delta";
      delta["id"] = event.tool_call_id;
      delta["name"] = event.tool_name;
      delta["argumentsDelta"] = event.text;
    }
    out["delta"] = std::move(delta);
    break;
  }
  case Kind::MessageEnd:
    out["type"] = "message_end";
    out["message"] = event.message;
    break;
  case Kind::ToolStart:
    out["type"] = "tool_execution_start";
    out["toolCallId"] = event.tool_call_id;
    out["toolName"] = event.tool_name;
    out["args"] = event.tool_arguments;
    break;
  case Kind::ToolEnd:
    out["type"] = "tool_execution_end";
    out["toolCallId"] = event.tool_call_id;
    out["toolName"] = event.tool_name;
    out["result"] = event.tool_message;
    out["isError"] = event.tool_message.value("isError", false);
    break;
  case Kind::AgentEnd:
    out["type"] = "agent_end";
    out["reason"] = event.reason;
    if (!event.error.empty()) {
      out["error"] = event.error;
    }
    break;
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

  std::filesystem::path session_path;
  if (!options.session_path.empty()) {
    session_path =
        options.session_path.is_absolute() ? options.session_path : cwd / options.session_path;
  } else if (options.continue_latest) {
    const auto latest = latest_session(session_dir, cwd);
    if (!latest) {
      std::cerr << "pi: 当前目录没有可继续的会话\n";
      return 1;
    }
    session_path = *latest;
  } else {
    session_path = new_session_path(session_dir, cwd);
  }

  std::unique_ptr<pi::session::Session> session;
  try {
    if (std::filesystem::exists(session_path)) {
      session = std::make_unique<pi::session::Session>(pi::session::Session::load(session_path));
    } else {
      session = std::make_unique<pi::session::Session>(
          pi::session::Session::create(session_path, cwd.native()));
    }
  } catch (const std::exception& e) {
    std::cerr << "pi: 打开会话失败: " << e.what() << '\n';
    return 1;
  }

  std::string api_key = options.api_key;
  if (api_key.empty()) {
    if (const char* env = std::getenv("DEEPSEEK_API_KEY"); env != nullptr && *env != '\0') {
      api_key = env;
    }
  }
  if (api_key.empty()) {
    std::cerr << "pi: 缺少 API key（--api-key 或 DEEPSEEK_API_KEY）\n";
    return 2;
  }

  pi::provider::Config config;
  config.base_url = options.base_url;
  config.api_key = std::move(api_key);
  config.model = options.model;

  auto provider = options.api == "anthropic" ? pi::provider::make_anthropic_provider(config)
                                             : pi::provider::make_openai_provider(config);

  pi::agent::ToolRegistry tools;
  pi::tool::register_builtin_tools(tools);

  pi::agent::AgentOptions agent_options;
  agent_options.system = options.system;
  agent_options.thinking = options.thinking;
  agent_options.effort = options.effort;
  agent_options.max_turns = options.max_turns;
  agent_options.cwd = cwd;

  pi::agent::AgentLoop loop(*provider, *session, tools, agent_options);

  g_active_loop.store(&loop, std::memory_order_relaxed);
  std::signal(SIGINT, on_sigint);

  std::string final_text;
  const bool json_mode = options.mode == "json";

  const auto on_event = [&](const pi::agent::AgentEvent& event) {
    if (json_mode) {
      std::cout << event_to_json(event).dump() << '\n';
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
      for (auto it = session->entries().rbegin(); it != session->entries().rend(); ++it) {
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
