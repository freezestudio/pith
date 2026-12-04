#include "rpc/run.hpp"
#include "base/fs.hpp"

#include "runtime/runtime.hpp"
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

int run(const config::Options& options) {
  int exit_code = 0;
  auto runtime = pi::runtime::build_runtime(options, exit_code);
  if (!runtime) {
    return exit_code;
  }

  pi::agent::AgentLoop loop(*runtime->provider, *runtime->session, *runtime->tools,
                            runtime->agent_options);
  loop.set_steering_mode(agent::queue_mode_from_string(runtime->settings.steering_mode));
  loop.set_follow_up_mode(agent::queue_mode_from_string(runtime->settings.follow_up_mode));
  if (runtime->settings.compaction_enabled_set) {
    loop.options().compaction.enabled = runtime->settings.compaction_enabled;
  }

  Meta meta;
  meta.cwd = pi::fs::to_generic_utf8(runtime->cwd);
  meta.session_file = pi::fs::to_utf8(runtime->session_path);
  meta.session_id = runtime->session->header().id;
  meta.provider = runtime->model.provider;
  meta.model = runtime->model.id;
  meta.model_name = runtime->model.name;
  meta.base_url = options.base_url_set ? options.base_url : runtime->model.base_url;
  meta.api = runtime->api;
  meta.thinking_level =
      runtime->agent_options.thinking ? runtime->agent_options.thinking_level : "off";
  meta.context_window = runtime->model.context_window;
  meta.max_tokens = runtime->model.max_tokens;
  meta.reasoning = runtime->model.reasoning;
  meta.image_input = runtime->model.image_input;
  for (const auto& diagnostic : runtime->model_diagnostics) {
    meta.diagnostics.push_back(provider::model_diagnostic_json(diagnostic));
  }

  ModelControl model_control;
  model_control.switch_model = [&runtime](const std::string& pattern, const std::string& provider,
                                          agent::AgentOptions& agent_options,
                                          provider::ModelInfo& selected, std::string& error) {
    auto result = runtime->switch_model(pattern, provider, agent_options);
    if (!result) {
      error = result.error().message;
      return false;
    }
    selected = *result;
    return true;
  };
  model_control.list_models = [&runtime]() { return runtime->registry.all(); };
  model_control.cycle_model = [&runtime](int delta, agent::AgentOptions& agent_options,
                                         provider::ModelInfo& selected, std::string& error) {
    const auto& cycle = runtime->model_cycle;
    if (cycle.empty()) {
      error = "没有可切换的模型";
      return false;
    }
    long long index = -1;
    for (std::size_t i = 0; i < cycle.size(); ++i) {
      if (cycle[i]->provider == runtime->model.provider && cycle[i]->id == runtime->model.id) {
        index = static_cast<long long>(i);
        break;
      }
    }
    const auto size = static_cast<long long>(cycle.size());
    if (index < 0) {
      index = delta >= 0 ? -1 : 0;
    }
    index = (index + delta) % size;
    if (index < 0) {
      index += size;
    }
    const auto* item = cycle[static_cast<std::size_t>(index)];
    if (item->provider == runtime->model.provider && item->id == runtime->model.id) {
      return false;
    }
    auto result =
        runtime->switch_model(item->provider + "/" + item->id, "", agent_options, "cycle");
    if (!result) {
      error = result.error().message;
      return false;
    }
    selected = *result;
    return true;
  };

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
    // 与 agent 内 bash 工具保持一致：--sandbox workspace 同样约束 RPC bash。
    context.sandbox = runtime->agent_options.sandbox;
    return bash->execute(agent::Json{{"command", command}}, context);
  };

  SessionControl session_control;
  session_control.seed_new = [&runtime](session::Session& session) {
    const auto& agent_options = runtime->agent_options;
    const std::string level = agent_options.thinking ? agent_options.thinking_level : "off";
    context::ensure_selection(session, runtime->model.provider, runtime->model.id, level);
    context::ensure_system_prompt(session, runtime->prompt, runtime->tool_specs);
  };
  session_control.notify = [&runtime](std::string_view event, const agent::Json& payload) {
    if (runtime->plugins) {
      runtime->plugins->notify(event, payload);
    }
  };
  session_control.intercept = [&runtime](std::string_view event, const agent::Json& payload,
                                         std::string& error) -> std::optional<agent::Json> {
    if (!runtime->plugins) {
      return std::optional<agent::Json>{payload};
    }
    auto result = runtime->plugins->intercept_session_event(event, payload);
    if (!result.allow) {
      error = result.reason;
      return std::nullopt;
    }
    return result.payload;
  };

  PluginControl plugin_control;
  plugin_control.snapshot = [&runtime]() { return runtime->plugin_status(); };
  plugin_control.commands = [&runtime]() {
    agent::Json commands = agent::Json::array();
    if (runtime->plugins) {
      for (const auto& command : runtime->plugins->commands()) {
        commands.push_back(agent::Json{{"name", command.name},
                                       {"description", command.description},
                                       {"argumentHint", command.argument_hint},
                                       {"source", "plugin"}});
      }
    }
    return commands;
  };
  plugin_control.execute_command = [&runtime](std::string_view name,
                                             std::string_view arguments)
      -> std::optional<agent::Json> {
    if (!runtime->plugins || !runtime->plugins->has_command(name)) {
      return std::nullopt;
    }
    auto result = runtime->plugins->execute_command(name, arguments);
    if (!result.error.empty()) {
      throw std::runtime_error(result.error);
    }
    return result.result;
  };

  g_active_loop.store(&loop, std::memory_order_relaxed);
  std::signal(SIGINT, on_sigint);

  Server server(loop, *runtime->session, runtime->resources, std::move(model_control),
                std::move(bash_control), std::move(session_control), std::move(plugin_control),
                std::move(meta), std::cin, std::cout);
  if (runtime->plugins) {
    runtime->plugins->set_ui_handler([&server](const agent::Json& request) {
      return server.handle_ui_request(request);
    });
  }
  runtime->set_plugin_hook_observer([&server](const agent::Json& payload) {
    server.notify_plugin_hook(payload);
  });
  const int result = server.serve();
  runtime->set_plugin_hook_observer({});
  if (runtime->plugins) {
    runtime->plugins->set_ui_handler({});
  }

  g_active_loop.store(nullptr, std::memory_order_relaxed);
  std::signal(SIGINT, SIG_DFL);
  return result;
}

} // namespace pi::rpc
