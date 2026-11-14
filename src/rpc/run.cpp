#include "rpc/run.hpp"

#include "cli/runtime.hpp"
#include "context/transcript.hpp"
#include "rpc/server.hpp"

#include <csignal>
#include <iostream>
#include <string>

namespace pi::rpc {

namespace {

std::atomic<pi::agent::AgentLoop*> g_active_loop{nullptr};

void on_sigint(int) {
  if (auto* loop = g_active_loop.load(std::memory_order_relaxed); loop != nullptr) {
    loop->abort();
  }
}

} // namespace

int run(const cli::Options& options) {
  int exit_code = 0;
  auto runtime = cli::build_runtime(options, exit_code);
  if (!runtime) {
    return exit_code;
  }

  pi::agent::AgentLoop loop(*runtime->provider, *runtime->session, *runtime->tools,
                            runtime->agent_options);

  Meta meta;
  meta.cwd = runtime->cwd.native();
  meta.session_file = runtime->session_path.native();
  meta.session_id = runtime->session->header().id;
  meta.provider = runtime->model.provider;
  meta.model = runtime->model.id;
  meta.base_url = options.base_url_set ? options.base_url : runtime->model.base_url;
  meta.api = runtime->api;
  meta.thinking_level =
      runtime->agent_options.thinking ? runtime->agent_options.thinking_level : "off";
  meta.context_window = runtime->model.context_window;
  meta.max_tokens = runtime->model.max_tokens;
  meta.reasoning = runtime->model.reasoning;
  meta.image_input = runtime->model.image_input;

  ModelControl model_control;
  model_control.switch_model = [&runtime](const std::string& pattern, const std::string& provider,
                                          agent::AgentOptions& agent_options,
                                          provider::ModelInfo& selected, std::string& error) {
    return runtime->switch_model(pattern, provider, agent_options, selected, error);
  };
  model_control.list_models = [&runtime]() { return runtime->registry.all(); };

  BashControl bash_control;
  bash_control.run = [&runtime](const std::string& command,
                                const std::atomic_bool* cancel) -> agent::ToolResult {
    if (runtime->tools == nullptr) {
      return agent::ToolResult{"bash tool unavailable", true, agent::Json::object()};
    }
    agent::Tool* bash = runtime->tools->find("bash");
    if (bash == nullptr) {
      return agent::ToolResult{"bash tool unavailable", true, agent::Json::object()};
    }
    agent::ToolContext context;
    context.cwd = runtime->cwd;
    context.abort = cancel;
    return bash->execute(agent::Json{{"command", command}}, context);
  };

  SessionControl session_control;
  session_control.seed_new = [&runtime](session::Session& session) {
    const auto& options = runtime->agent_options;
    const std::string level = options.thinking ? options.thinking_level : "off";
    context::ensure_selection(session, runtime->model.provider, runtime->model.id, level);
    context::ensure_system_prompt(session, runtime->prompt, runtime->tool_specs);
  };

  g_active_loop.store(&loop, std::memory_order_relaxed);
  std::signal(SIGINT, on_sigint);

  Server server(loop, *runtime->session, runtime->resources, std::move(model_control),
                std::move(bash_control), std::move(session_control), std::move(meta), std::cin,
                std::cout);
  const int result = server.serve();

  g_active_loop.store(nullptr, std::memory_order_relaxed);
  std::signal(SIGINT, SIG_DFL);
  return result;
}

} // namespace pi::rpc
