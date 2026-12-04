#include "rpc/server.hpp"
#include "base/fs.hpp"
#include "base/json.hpp"

#include "agent/event_json.hpp"
#include "config/paths.hpp"
#include "context/settings.hpp"
#include "session/export_html.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <istream>
#include <ostream>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace pi::rpc {

namespace {

using Json = agent::Json;

std::string_view role_of(const Json& message) {
  const auto it = message.find("role");
  return it != message.end() && it->is_string() ? it->get_ref<const std::string&>()
                                                : std::string_view{};
}

bool message_has_block(const Json& message, std::string_view type) {
  const auto content = message.find("content");
  if (content == message.end() || !content->is_array()) {
    return false;
  }
  return std::any_of(content->begin(), content->end(), [&](const Json& block) {
    return block.is_object() && block.value("type", "") == type;
  });
}

std::int64_t usage_value(const Json& usage, std::string_view key) {
  const auto value = usage.find(std::string{key});
  return value != usage.end() && value->is_number() ? value->get<std::int64_t>() : 0;
}

std::string_view queue_mode_name(agent::QueueMode mode) {
  return mode == agent::QueueMode::OneAtATime ? "one-at-a-time" : "all";
}

double usage_cost(const Json& usage) {
  const auto cost = usage.find("cost");
  if (cost == usage.end() || !cost->is_object()) {
    return 0.0;
  }
  const auto total = cost->find("total");
  return total != cost->end() && total->is_number() ? total->get<double>() : 0.0;
}

std::string expand_message(std::string message, const context::Resources& resources,
                           std::string& error) {
  auto expanded = context::expand_input(message, resources);
  if (!expanded) {
    error = expanded.error().message;
    return message;
  }
  if (*expanded) {
    return std::move(**expanded);
  }
  return message;
}

bool read_message(const Json& command, std::string& out, std::string& error) {
  const auto it = command.find("message");
  if (it == command.end() || !it->is_string()) {
    error = "缺少 message 参数";
    return false;
  }
  out = it->get<std::string>();
  return true;
}

} // namespace

Server::Server(agent::AgentLoop& loop, session::Session& session, context::Resources resources,
               ModelControl model_control, BashControl bash_control, SessionControl session_control,
               PluginControl plugin_control, Meta meta, std::istream& input, std::ostream& output)
    : loop_(loop), session_(session), resources_(std::move(resources)),
      model_control_(std::move(model_control)), bash_control_(std::move(bash_control)),
      session_control_(std::move(session_control)), plugin_control_(std::move(plugin_control)),
      meta_(std::move(meta)), input_(input), output_(output) {
  loop_.options().confirm_tool = [this](const std::string& tool, const agent::Json& args,
                                        const std::string& reason, const std::atomic_bool* abort) {
    return request_permission(tool, args, reason, abort);
  };
}

Server::~Server() {
  shutdown();
}

int Server::serve() {
  std::string line;
  while (std::getline(input_, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.empty()) {
      continue;
    }
    handle_line(line);
  }
  shutdown();
  return 0;
}

void Server::shutdown() {
  if (busy_.load()) {
    loop_.abort();
  }
  if (worker_.joinable()) {
    worker_.join();
  }
  bash_abort_.store(true);
  if (bash_worker_.joinable()) {
    bash_worker_.join();
  }
}

void Server::write(Json record) {
  std::lock_guard lock(write_mutex_);
  output_ << dump_json(record) << '\n';
  output_.flush();
}

void Server::respond(const std::string& id, const std::string& command, Json data) {
  Json out = Json::object();
  if (!id.empty()) {
    out["id"] = id;
  }
  out["type"] = "response";
  out["command"] = command;
  out["success"] = true;
  if (!data.is_null()) {
    out["data"] = std::move(data);
  }
  write(std::move(out));
}

void Server::respond_error(const std::string& id, const std::string& command,
                           const std::string& error) {
  Json out = Json::object();
  if (!id.empty()) {
    out["id"] = id;
  }
  out["type"] = "response";
  out["command"] = command;
  out["success"] = false;
  out["error"] = error;
  write(std::move(out));
}

void Server::handle_line(const std::string& line) {
  Json command;
  try {
    command = Json::parse(line);
  } catch (const std::exception& e) {
    respond_error({}, "parse", std::string{"Failed to parse command: "} + e.what());
    return;
  }
  if (!command.is_object()) {
    respond_error({}, "parse", "Failed to parse command: 顶层必须是 JSON 对象");
    return;
  }

  std::string id;
  const auto id_it = command.find("id");
  if (id_it != command.end() && id_it->is_string()) {
    id = id_it->get<std::string>();
  }

  const auto type_it = command.find("type");
  if (type_it == command.end() || !type_it->is_string()) {
    respond_error(id, "parse", "缺少字符串 type");
    return;
  }

  handle_command(command, id, type_it->get<std::string>());
}

void Server::handle_command(const Json& command, const std::string& id, const std::string& type) {
  if (type == "prompt") {
    cmd_prompt(command, id);
  } else if (type == "steer") {
    cmd_steer(command, id, false);
  } else if (type == "follow_up") {
    cmd_steer(command, id, true);
  } else if (type == "abort") {
    cmd_abort(id);
  } else if (type == "clear_queue") {
    cmd_clear_queue(id);
  } else if (type == "get_state") {
    cmd_get_state(id);
  } else if (type == "get_messages") {
    cmd_get_messages(id);
  } else if (type == "get_last_assistant_text") {
    cmd_get_last_assistant_text(id);
  } else if (type == "get_session_stats") {
    cmd_get_session_stats(id);
  } else if (type == "get_entries") {
    cmd_get_entries(command, id);
  } else if (type == "get_tree") {
    cmd_get_tree(id);
  } else if (type == "compact") {
    cmd_compact(command, id);
  } else if (type == "set_auto_compaction") {
    cmd_set_auto_compaction(command, id);
  } else if (type == "set_model") {
    cmd_set_model(command, id);
  } else if (type == "get_available_models") {
    cmd_get_available_models(id);
  } else if (type == "cycle_model") {
    cmd_cycle_model(id);
  } else if (type == "set_thinking_level") {
    cmd_set_thinking_level(command, id);
  } else if (type == "cycle_thinking_level") {
    cmd_cycle_thinking_level(id);
  } else if (type == "get_available_thinking_levels") {
    cmd_get_available_thinking_levels(id);
  } else if (type == "set_auto_retry") {
    cmd_set_auto_retry(command, id);
  } else if (type == "abort_retry") {
    cmd_abort_retry(id);
  } else if (type == "set_steering_mode") {
    cmd_set_steering_mode(command, id);
  } else if (type == "set_follow_up_mode") {
    cmd_set_follow_up_mode(command, id);
  } else if (type == "get_commands") {
    cmd_get_commands(id);
  } else if (type == "get_plugins") {
    cmd_get_plugins(id);
  } else if (type == "permission_response") {
    cmd_permission_response(command, id);
  } else if (type == "extension_ui_response") {
    cmd_extension_ui_response(command, id);
  } else if (type == "set_session_name") {
    cmd_set_session_name(command, id);
  } else if (type == "bash") {
    cmd_bash(command, id);
  } else if (type == "abort_bash") {
    cmd_abort_bash(id);
  } else if (type == "export_html") {
    cmd_export_html(command, id);
  } else if (type == "new_session") {
    cmd_new_session(id);
  } else if (type == "clone") {
    cmd_clone(id);
  } else if (type == "fork") {
    cmd_fork(command, id);
  } else if (type == "switch_session") {
    cmd_switch_session(command, id);
  } else if (type == "get_fork_messages") {
    cmd_get_fork_messages(id);
  } else {
    respond_error(id, type, "Unsupported command: " + type);
  }
}

void Server::cmd_prompt(const Json& command, const std::string& id) {
  std::string message;
  std::string error;
  if (!read_message(command, message, error)) {
    respond_error(id, "prompt", error);
    return;
  }

  // 插件命令：/name args 先交给插件执行；返回 prompt 时再走正常 prompt 流程。
  if (plugin_control_.execute_command && !message.empty() && message.front() == '/') {
    const std::size_t space = message.find_first_of(" \t");
    const std::string name =
        message.substr(1, space == std::string::npos ? std::string::npos : space - 1);
    const std::string arguments =
        space == std::string::npos ? std::string{} : message.substr(space + 1);
    std::optional<agent::Json> result;
    try {
      result = plugin_control_.execute_command(name, arguments);
    } catch (const std::exception& e) {
      respond_error(id, "prompt", e.what());
      return;
    }
    if (result) {
      if (const auto prompt = result->find("prompt");
          prompt != result->end() && prompt->is_string()) {
        message = prompt->get<std::string>();
      } else {
        const std::string notice =
            result->value("message", "plugin command handled: " + name);
        respond(id, "prompt", Json{{"disposition", "handled"}, {"message", notice}});
        return;
      }
    }
  }

  message = expand_message(std::move(message), resources_, error);
  if (!error.empty()) {
    respond_error(id, "prompt", error);
    return;
  }

  std::string behavior;
  const auto behavior_it = command.find("streamingBehavior");
  if (behavior_it != command.end() && behavior_it->is_string()) {
    behavior = behavior_it->get<std::string>();
  }

  if (busy_.load(std::memory_order_relaxed)) {
    if (behavior == "steer") {
      loop_.steer(std::move(message));
      respond(id, "prompt", Json{{"disposition", "queued"}});
    } else if (behavior == "followUp") {
      loop_.follow_up(std::move(message));
      respond(id, "prompt", Json{{"disposition", "queued"}});
    } else {
      respond_error(id, "prompt",
                    "Agent is already streaming. Specify streamingBehavior (steer/followUp).");
    }
    return;
  }

  if (worker_.joinable()) {
    worker_.join();
  }
  loop_.clear_abort();
  busy_.store(true, std::memory_order_relaxed);
  respond(id, "prompt", Json{{"disposition", "started"}});
  start_worker(std::move(message));
}

void Server::cmd_steer(const Json& command, const std::string& id, bool follow_up) {
  std::string message;
  std::string error;
  const std::string name = follow_up ? "follow_up" : "steer";
  if (!read_message(command, message, error)) {
    respond_error(id, name, error);
    return;
  }

  message = expand_message(std::move(message), resources_, error);
  if (!error.empty()) {
    respond_error(id, name, error);
    return;
  }
  if (follow_up) {
    loop_.follow_up(std::move(message));
  } else {
    loop_.steer(std::move(message));
  }
  respond(id, name, Json{{"disposition", "queued"}});
}

void Server::cmd_abort(const std::string& id) {
  loop_.abort();
  {
    std::unique_lock lock(state_mutex_);
    idle_cv_.wait(lock, [this] { return !busy_.load(std::memory_order_relaxed); });
  }
  respond(id, "abort", Json(nullptr));
}

void Server::cmd_clear_queue(const std::string& id) {
  agent::QueuedMessages queued = loop_.clear_queue();
  Json steering = Json::array();
  for (auto& text : queued.steering) {
    steering.push_back(std::move(text));
  }
  Json follow_up = Json::array();
  for (auto& text : queued.follow_up) {
    follow_up.push_back(std::move(text));
  }
  respond(id, "clear_queue",
          Json{{"steering", std::move(steering)}, {"followUp", std::move(follow_up)}});
}

Json Server::model_object() const {
  return Json{
      {"id", meta_.model},
      {"name", meta_.model_name.empty() ? meta_.model : meta_.model_name},
      {"api", meta_.api},
      {"provider", meta_.provider},
      {"baseUrl", meta_.base_url},
      {"reasoning", meta_.reasoning},
      {"contextWindow", meta_.context_window},
      {"maxTokens", meta_.max_tokens},
      {"input", meta_.image_input ? Json::array({"text", "image"}) : Json::array({"text"})}};
}

void Server::cmd_get_state(const std::string& id) {
  Json data = Json::object();
  data["model"] = model_object();
  data["thinkingLevel"] = meta_.thinking_level;
  data["isStreaming"] = busy_.load(std::memory_order_relaxed);
  data["isCompacting"] = loop_.is_compacting();
  data["steeringMode"] = queue_mode_name(loop_.steering_mode());
  data["followUpMode"] = queue_mode_name(loop_.follow_up_mode());
  data["sessionFile"] = meta_.session_file;
  data["sessionId"] = meta_.session_id;
  data["sessionName"] = session_.session_name();
  data["cwd"] = meta_.cwd;
  data["messageCount"] = session_.message_count();
  data["pendingMessageCount"] = loop_.queued_count();
  data["autoCompactionEnabled"] = loop_.options().compaction.enabled;
  data["sandbox"] = loop_.options().sandbox.workspace_only ? "workspace" : "off";
  data["sandboxBackend"] = tool::sandbox_backend_name(loop_.options().sandbox);
  data["contextTokens"] = loop_.estimated_context_tokens();
  data["contextWindow"] = meta_.context_window > 0 ? meta_.context_window
                                                  : loop_.options().compaction.context_window;
  data["diagnostics"] = meta_.diagnostics;
  respond(id, "get_state", std::move(data));
}

void Server::cmd_get_messages(const std::string& id) {
  Json messages = Json::array();
  for (const auto& message : session_.message_snapshot()) {
    messages.push_back(message);
  }
  respond(id, "get_messages", Json{{"messages", std::move(messages)}});
}

void Server::cmd_get_last_assistant_text(const std::string& id) {
  const std::string text = session::last_assistant_text(session_);
  respond(id, "get_last_assistant_text",
          text.empty() ? Json{{"text", nullptr}} : Json{{"text", text}});
}

void Server::cmd_get_session_stats(const std::string& id) {
  const auto messages = session_.message_snapshot();

  std::size_t user_messages = 0;
  std::size_t assistant_messages = 0;
  std::size_t tool_calls = 0;
  std::size_t tool_results = 0;
  std::int64_t input = 0;
  std::int64_t output = 0;
  std::int64_t cache_read = 0;
  std::int64_t cache_write = 0;
  double cost = 0.0;

  for (const auto& message : messages) {
    const auto role = role_of(message);
    if (role == "user") {
      ++user_messages;
    } else if (role == "assistant") {
      ++assistant_messages;
      if (message_has_block(message, "toolCall")) {
        const auto content = message.find("content");
        tool_calls += static_cast<std::size_t>(
            std::count_if(content->begin(), content->end(), [](const Json& block) {
              return block.is_object() && block.value("type", "") == "toolCall";
            }));
      }
    } else if (role == "toolResult") {
      ++tool_results;
    }
  }

  // 与 pi 一致：assistant 消息 + compaction / branch_summary 的 usage 都计入。
  for (const auto& usage : session_.usage_snapshot()) {
    input += usage_value(usage, "input");
    output += usage_value(usage, "output");
    cache_read += usage_value(usage, "cacheRead");
    cache_write += usage_value(usage, "cacheWrite");
    cost += usage_cost(usage);
  }

  const std::int64_t prompt_tokens = input + cache_read + cache_write;
  const double cache_hit_rate =
      prompt_tokens > 0 ? static_cast<double>(cache_read) * 100.0 / prompt_tokens : 0.0;

  Json tokens = Json{{"input", input},
                     {"output", output},
                     {"cacheRead", cache_read},
                     {"cacheWrite", cache_write},
                     {"total", input + output + cache_read + cache_write}};

  const std::int64_t context_tokens = loop_.estimated_context_tokens();
  const std::int64_t context_window = loop_.options().compaction.context_window;
  const int percent =
      context_window > 0 ? static_cast<int>(context_tokens * 100 / context_window) : 0;

  respond(id, "get_session_stats",
          Json{{"sessionFile", meta_.session_file},
               {"sessionId", meta_.session_id},
               {"userMessages", user_messages},
               {"assistantMessages", assistant_messages},
               {"toolCalls", tool_calls},
               {"toolResults", tool_results},
               {"totalMessages", messages.size()},
               {"tokens", std::move(tokens)},
               {"cost", cost},
               {"cacheHitRate", cache_hit_rate},
               {"contextUsage", Json{{"tokens", context_tokens},
                                     {"contextWindow", context_window},
                                     {"percent", percent}}}});
}

void Server::cmd_get_entries(const Json& command, const std::string& id) {
  // 一次读取一致快照：agent 写线程可能同时在 append。
  const auto snapshot = session_.snapshot();
  const auto& entries = snapshot.entries;
  std::size_t start = 0;
  if (const auto since = command.find("since");
      since != command.end() && since->is_string() && !since->get<std::string>().empty()) {
    const std::string target = since->get<std::string>();
    bool found = false;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (entries[i].id() == target) {
        start = i + 1;
        found = true;
        break;
      }
    }
    if (!found) {
      respond_error(id, "get_entries", "Unknown entry id: " + target);
      return;
    }
  }

  Json result = Json::array();
  for (std::size_t i = start; i < entries.size(); ++i) {
    result.push_back(entries[i].raw());
  }
  respond(id, "get_entries",
          Json{{"entries", std::move(result)},
               {"leafId", snapshot.leaf_id ? Json(*snapshot.leaf_id) : Json(nullptr)}});
}

void Server::cmd_get_tree(const std::string& id) {
  const auto snapshot = session_.snapshot();
  const auto& entries = snapshot.entries;
  std::unordered_map<std::string, std::size_t> index;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    index.emplace(std::string{entries[i].id()}, i);
  }

  std::unordered_map<std::string, std::vector<std::size_t>> children;
  std::vector<std::size_t> roots;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto parent = entries[i].parent_id();
    if (!parent || !index.contains(std::string{*parent})) {
      roots.push_back(i);
    } else {
      children[std::string{*parent}].push_back(i);
    }
  }

  std::function<Json(std::size_t)> build = [&](std::size_t idx) {
    Json node = Json::object();
    node["entry"] = entries[idx].raw();
    Json child_nodes = Json::array();
    const auto it = children.find(std::string{entries[idx].id()});
    if (it != children.end()) {
      for (const std::size_t child : it->second) {
        child_nodes.push_back(build(child));
      }
    }
    node["children"] = std::move(child_nodes);
    return node;
  };

  Json tree = Json::array();
  for (const std::size_t root : roots) {
    tree.push_back(build(root));
  }
  respond(id, "get_tree",
          Json{{"tree", std::move(tree)},
               {"leafId", snapshot.leaf_id ? Json(*snapshot.leaf_id) : Json(nullptr)}});
}

void Server::cmd_compact(const Json& command, const std::string& id) {
  if (busy_.load(std::memory_order_relaxed)) {
    respond_error(id, "compact", "Agent is running. Abort or wait before compacting.");
    return;
  }

  std::string instructions;
  if (const auto it = command.find("customInstructions"); it != command.end() && it->is_string()) {
    instructions = it->get<std::string>();
  }
  std::string blocked;
  auto allowed = intercept_session("session_before_compact",
                                   Json{{"instructions", instructions}}, blocked);
  if (!allowed) {
    respond_error(id, "compact", blocked.empty() ? "cancelled by plugin" : blocked);
    return;
  }
  notify_session("session_before_compact", *allowed);
  instructions = allowed->value("instructions", instructions);

  const auto outcome = loop_.compact(instructions, [this](const agent::AgentEvent& event) {
    write(agent::agent_event_to_json(event));
  });

  if (outcome.aborted) {
    respond_error(id, "compact", "Operation aborted");
    return;
  }
  if (!outcome.compacted) {
    respond_error(id, "compact", outcome.error.empty() ? "Compaction failed" : outcome.error);
    return;
  }

  respond(id, "compact",
          Json{{"summary", outcome.summary},
               {"firstKeptEntryId", outcome.first_kept_entry_id},
               {"tokensBefore", outcome.tokens_before},
               {"estimatedTokensAfter", outcome.tokens_after},
               {"usage", outcome.usage}});
}

void Server::cmd_set_auto_compaction(const Json& command, const std::string& id) {
  const auto it = command.find("enabled");
  if (it == command.end() || !it->is_boolean()) {
    respond_error(id, "set_auto_compaction", "缺少布尔参数 enabled");
    return;
  }
  loop_.options().compaction.enabled = it->get<bool>();
  respond(id, "set_auto_compaction", Json(nullptr));
}

void Server::cmd_set_model(const Json& command, const std::string& id) {
  if (!model_control_.switch_model) {
    respond_error(id, "set_model", "Model switching is not available");
    return;
  }
  const std::string provider = command.value("provider", "");
  const std::string model_id = command.value("modelId", "");
  if (model_id.empty()) {
    respond_error(id, "set_model", "缺少 modelId");
    return;
  }
  if (busy_.load(std::memory_order_relaxed)) {
    respond_error(id, "set_model", "Agent is running. Abort or wait before switching models.");
    return;
  }

  provider::ModelInfo selected;
  std::string error;
  if (!model_control_.switch_model(model_id, provider, loop_.options(), selected, error)) {
    respond_error(id, "set_model", error);
    return;
  }
  loop_.cancel_cache_warming();
  meta_.provider = selected.provider;
  meta_.model = selected.id;
  meta_.api = selected.api;
  meta_.base_url = selected.base_url;
  meta_.context_window = selected.context_window;
  meta_.max_tokens = selected.max_tokens;
  meta_.reasoning = selected.reasoning;
  meta_.image_input = selected.image_input;
  meta_.thinking_level = loop_.options().thinking ? loop_.options().thinking_level : "off";
  respond(id, "set_model", model_object());
}

void Server::cmd_set_session_name(const Json& command, const std::string& id) {
  const auto it = command.find("name");
  if (it == command.end() || !it->is_string() || it->get<std::string>().empty()) {
    respond_error(id, "set_session_name", "Session name cannot be empty");
    return;
  }
  const std::string name = it->get<std::string>();
  if (session_.session_name() != name) {
    try {
      session_.append_session_info(name);
      if (session_control_.notify) {
        session_control_.notify("session_info_changed", Json{{"name", name}});
      }
    } catch (const std::exception& e) {
      respond_error(id, "set_session_name", e.what());
      return;
    }
  }
  respond(id, "set_session_name", Json(nullptr));
}

void Server::cmd_bash(const Json& command, const std::string& id) {
  const auto it = command.find("command");
  if (it == command.end() || !it->is_string() || it->get<std::string>().empty()) {
    respond_error(id, "bash", "缺少 command 参数");
    return;
  }
  if (!bash_control_.run) {
    respond_error(id, "bash", "Bash is not available");
    return;
  }
  bool expected = false;
  if (!bash_busy_.compare_exchange_strong(expected, true)) {
    respond_error(id, "bash", "Bash is already running");
    return;
  }
  if (bash_worker_.joinable()) {
    bash_worker_.join();
  }
  bash_abort_.store(false, std::memory_order_relaxed);
  const std::string shell_command = it->get<std::string>();
  bash_worker_ = std::thread([this, shell_command, id] {
    agent::ToolResult result;
    try {
      result = bash_control_.run(shell_command, &bash_abort_);
    } catch (const std::exception& e) {
      result.text = e.what();
      result.is_error = true;
    }
    Json data = Json::object();
    data["output"] = result.text;
    data["isError"] = result.is_error;
    data["cancelled"] = bash_abort_.load(std::memory_order_relaxed);
    data["exitCode"] = Json(nullptr);
    data["truncated"] = false;
    if (result.details.is_object()) {
      const auto exit_code = result.details.find("exitCode");
      if (exit_code != result.details.end()) {
        data["exitCode"] = *exit_code;
      }
      data["truncated"] = result.details.contains("truncation");
      const auto full = result.details.find("fullOutputPath");
      if (full != result.details.end()) {
        data["fullOutputPath"] = *full;
      }
      const auto full_error = result.details.find("fullOutputError");
      if (full_error != result.details.end()) {
        data["fullOutputError"] = *full_error;
      }
    }
    respond(id, "bash", std::move(data));
    bash_busy_.store(false, std::memory_order_relaxed);
  });
}

void Server::cmd_abort_bash(const std::string& id) {
  bash_abort_.store(true, std::memory_order_relaxed);
  // 等 worker 真正结束，避免紧接着的 new_session/clone/fork 看到 bash 仍在运行。
  if (bash_worker_.joinable()) {
    bash_worker_.join();
  }
  respond(id, "abort_bash", Json(nullptr));
}

void Server::cmd_export_html(const Json& command, const std::string& id) {
  std::filesystem::path output;
  const auto it = command.find("outputPath");
  if (it != command.end() && it->is_string() && !it->get<std::string>().empty()) {
    output = it->get<std::string>();
    if (output.is_relative()) {
      output = pi::fs::from_utf8(meta_.cwd) / output;
    }
  }
  try {
    const auto written = session::export_html(session_, output);
    respond(id, "export_html", Json{{"path", pi::fs::to_utf8(written)}});
  } catch (const std::exception& e) {
    respond_error(id, "export_html", e.what());
  }
}

void Server::refresh_meta_session() {
  meta_.session_file = pi::fs::to_utf8(session_.path());
  meta_.session_id = session_.header().id;
  meta_.cwd = session_.header().cwd;
}

std::filesystem::path Server::new_session_file() const {
  std::string stamp = session::utc_timestamp_now();
  for (char& ch : stamp) {
    if (ch == ':' || ch == '.') {
      ch = '-';
    }
  }
  std::filesystem::path dir = session_.path().parent_path();
  if (dir.empty()) {
    dir = std::filesystem::current_path();
  }
  return dir / (stamp + "_" + session::generate_session_id() + ".jsonl");
}

void Server::cmd_new_session(const std::string& id) {
  if (busy_.load() || bash_busy_.load()) {
    respond_error(id, "new_session", "Agent or bash is running. Abort or wait first.");
    return;
  }
  const auto path = new_session_file();
  std::string blocked;
  auto allowed = intercept_session("session_before_new", Json{{"path", pi::fs::to_utf8(path)}}, blocked);
  if (!allowed) {
    respond_error(id, "new_session", blocked.empty() ? "cancelled by plugin" : blocked);
    return;
  }
  notify_session("session_before_new", *allowed);
  try {
    session_.switch_to(path, meta_.cwd);
    if (session_control_.seed_new) {
      session_control_.seed_new(session_);
    }
  } catch (const std::exception& e) {
    respond_error(id, "new_session", e.what());
    return;
  }
  (void)loop_.clear_queue();
  loop_.clear_abort();
  refresh_meta_session();
  notify_session("session_new", Json{{"path", pi::fs::to_utf8(path)}});
  respond(id, "new_session", Json{{"cancelled", false}});
}

void Server::cmd_clone(const std::string& id) {
  if (busy_.load() || bash_busy_.load()) {
    respond_error(id, "clone", "Agent or bash is running. Abort or wait first.");
    return;
  }
  const auto path = new_session_file();
  std::string blocked;
  auto allowed = intercept_session("session_before_clone",
                                   Json{{"source", pi::fs::to_utf8(session_.path())},
                                        {"path", pi::fs::to_utf8(path)}},
                                   blocked);
  if (!allowed) {
    respond_error(id, "clone", blocked.empty() ? "cancelled by plugin" : blocked);
    return;
  }
  notify_session("session_before_clone", *allowed);
  try {
    config::fork_session(session_.path(), path, meta_.cwd);
    session_.switch_to(path);
  } catch (const std::exception& e) {
    respond_error(id, "clone", e.what());
    return;
  }
  (void)loop_.clear_queue();
  loop_.clear_abort();
  refresh_meta_session();
  notify_session("session_clone", Json{{"path", pi::fs::to_utf8(path)}});
  respond(id, "clone", Json{{"cancelled", false}});
}

void Server::cmd_fork(const Json& command, const std::string& id) {
  if (busy_.load() || bash_busy_.load()) {
    respond_error(id, "fork", "Agent or bash is running. Abort or wait first.");
    return;
  }
  const std::string entry_id = command.value("entryId", "");
  const auto path = new_session_file();
  std::string blocked;
  auto allowed = intercept_session("session_before_fork",
                                   Json{{"source", pi::fs::to_utf8(session_.path())},
                                        {"path", pi::fs::to_utf8(path)},
                                        {"entryId", entry_id}},
                                   blocked);
  if (!allowed) {
    respond_error(id, "fork", blocked.empty() ? "cancelled by plugin" : blocked);
    return;
  }
  notify_session("session_before_fork", *allowed);
  try {
    if (entry_id.empty()) {
      config::fork_session(session_.path(), path, meta_.cwd);
    } else {
      session_.create_branched_session(path, entry_id, meta_.cwd);
    }
    session_.switch_to(path);
  } catch (const std::exception& e) {
    respond_error(id, "fork", e.what());
    return;
  }
  (void)loop_.clear_queue();
  loop_.clear_abort();
  refresh_meta_session();
  notify_session("session_fork", Json{{"path", pi::fs::to_utf8(path)}, {"entryId", entry_id}});
  respond(id, "fork", Json{{"text", ""}, {"cancelled", false}});
}

void Server::cmd_switch_session(const Json& command, const std::string& id) {
  if (busy_.load() || bash_busy_.load()) {
    respond_error(id, "switch_session", "Agent or bash is running. Abort or wait first.");
    return;
  }
  std::string value = command.value("sessionPath", "");
  if (value.empty()) {
    respond_error(id, "switch_session", "缺少 sessionPath");
    return;
  }
  std::string blocked;
  auto allowed = intercept_session("session_before_switch", Json{{"path", value}}, blocked);
  if (!allowed) {
    respond_error(id, "switch_session", blocked.empty() ? "cancelled by plugin" : blocked);
    return;
  }
  notify_session("session_before_switch", *allowed);
  value = allowed->value("path", value);
  std::filesystem::path path = value;
  if (path.is_relative()) {
    path = pi::fs::from_utf8(meta_.cwd) / path;
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    respond_error(id, "switch_session", "会话文件不存在: " + pi::fs::to_utf8(path));
    return;
  }
  try {
    const auto probe = session::Session::load(path);
    if (const std::string target_cwd = probe.header().cwd;
        !target_cwd.empty() && target_cwd != meta_.cwd) {
      std::error_code cwd_ec;
      if (!std::filesystem::is_directory(pi::fs::from_utf8(target_cwd), cwd_ec)) {
        respond_error(id, "switch_session", "会话目录不存在: " + target_cwd);
        return;
      }
      // 与 pi 一致：切换会话同时切换工作目录。
      meta_.cwd = target_cwd;
      loop_.options().cwd = pi::fs::from_utf8(target_cwd);
      if (loop_.options().sandbox.workspace_only) {
        std::error_code canonical_ec;
        loop_.options().sandbox.root =
            std::filesystem::weakly_canonical(target_cwd, canonical_ec);
      }
    }
    session_.switch_to(path);
  } catch (const std::exception& e) {
    respond_error(id, "switch_session", e.what());
    return;
  }
  (void)loop_.clear_queue();
  loop_.clear_abort();
  refresh_meta_session();
  notify_session("session_switch", Json{{"path", pi::fs::to_utf8(path)}});
  respond(id, "switch_session", Json{{"cancelled", false}});
}

void Server::cmd_get_fork_messages(const std::string& id) {
  const auto snapshot = session_.snapshot();
  Json messages = Json::array();
  for (const auto* entry : snapshot.active_branch()) {
    if (!entry->is_message()) {
      continue;
    }
    const auto message = entry->message();
    if (message.role() != "user") {
      continue;
    }
    const std::string text = message.text();
    if (text.empty()) {
      continue;
    }
    messages.push_back(Json{{"entryId", std::string{entry->id()}}, {"text", text}});
  }
  respond(id, "get_fork_messages", Json{{"messages", std::move(messages)}});
}

void Server::cmd_get_available_models(const std::string& id) {
  Json models = Json::array();
  if (model_control_.list_models) {
    for (const auto& model : model_control_.list_models()) {
      models.push_back(Json{
          {"id", model.id},
          {"name", model.name},
          {"api", model.api},
          {"provider", model.provider},
          {"baseUrl", model.base_url},
          {"reasoning", model.reasoning},
          {"contextWindow", model.context_window},
          {"maxTokens", model.max_tokens},
          {"input", model.image_input ? Json::array({"text", "image"}) : Json::array({"text"})}});
    }
  }
  respond(id, "get_available_models", Json{{"models", std::move(models)}});
}

void Server::cmd_cycle_model(const std::string& id) {
  if (!model_control_.cycle_model) {
    respond_error(id, "cycle_model", "Model cycling is not available");
    return;
  }
  if (busy_.load(std::memory_order_relaxed)) {
    respond_error(id, "cycle_model", "Agent is running. Abort or wait before switching models.");
    return;
  }
  provider::ModelInfo selected;
  std::string error;
  if (!model_control_.cycle_model(1, loop_.options(), selected, error)) {
    if (error.empty()) {
      respond(id, "cycle_model", Json(nullptr));
    } else {
      respond_error(id, "cycle_model", error);
    }
    return;
  }
  loop_.cancel_cache_warming();
  meta_.provider = selected.provider;
  meta_.model = selected.id;
  meta_.api = selected.api;
  meta_.base_url = selected.base_url;
  meta_.context_window = selected.context_window;
  meta_.max_tokens = selected.max_tokens;
  meta_.reasoning = selected.reasoning;
  meta_.image_input = selected.image_input;
  meta_.thinking_level = loop_.options().thinking ? loop_.options().thinking_level : "off";
  respond(id, "cycle_model", model_object());
}

std::vector<std::string> Server::available_thinking_levels() const {
  if (!meta_.reasoning) {
    return {"off"};
  }
  return {"off", "minimal", "low", "medium", "high"};
}

bool Server::apply_thinking_level(const std::string& requested) {
  if (!context::valid_thinking_level(requested)) {
    return false;
  }
  const auto levels = available_thinking_levels();
  std::string level = requested;
  if (std::find(levels.begin(), levels.end(), level) == levels.end()) {
    // 与 pi 一致：不支持的级别向下 clamp。
    static const std::vector<std::string> order = {"max", "xhigh",   "high", "medium",
                                                   "low", "minimal", "off"};
    auto it = std::find(order.begin(), order.end(), requested);
    level = "off";
    for (; it != order.end(); ++it) {
      if (std::find(levels.begin(), levels.end(), *it) != levels.end()) {
        level = *it;
        break;
      }
    }
  }

  const auto effort_for = [](std::string_view value) {
    if (value == "minimal" || value == "low") {
      return std::string{"low"};
    }
    if (value == "xhigh" || value == "max") {
      return std::string{"max"};
    }
    return std::string{value};
  };

  const std::string previous =
      loop_.options().thinking ? loop_.options().thinking_level : std::string{"off"};
  loop_.options().thinking = level != "off";
  loop_.options().thinking_level = level;
  loop_.options().effort = effort_for(level);
  meta_.thinking_level = level;
  session_.append_thinking_level(level);
  if (level != previous && session_control_.notify) {
    session_control_.notify("thinking_level_select",
                            Json{{"level", level}, {"previousLevel", previous}});
  }
  return true;
}

void Server::cmd_set_thinking_level(const Json& command, const std::string& id) {
  const std::string level = command.value("level", "");
  if (level.empty()) {
    respond_error(id, "set_thinking_level", "缺少 level 参数");
    return;
  }
  if (!apply_thinking_level(level)) {
    respond_error(id, "set_thinking_level", "未知 thinking 级别: " + level);
    return;
  }
  respond(id, "set_thinking_level", Json{{"level", meta_.thinking_level}});
}

void Server::cmd_cycle_thinking_level(const std::string& id) {
  const auto levels = available_thinking_levels();
  if (levels.size() <= 1) {
    respond(id, "cycle_thinking_level", Json(nullptr));
    return;
  }
  const std::string current = meta_.thinking_level;
  auto it = std::find(levels.begin(), levels.end(), current);
  const std::size_t index =
      it == levels.end() ? 0 : (static_cast<std::size_t>(it - levels.begin()) + 1) % levels.size();
  (void)apply_thinking_level(levels[index]);
  respond(id, "cycle_thinking_level", Json{{"level", meta_.thinking_level}});
}

void Server::cmd_get_available_thinking_levels(const std::string& id) {
  respond(id, "get_available_thinking_levels", Json{{"levels", available_thinking_levels()}});
}

void Server::cmd_set_auto_retry(const Json& command, const std::string& id) {
  const auto it = command.find("enabled");
  if (it == command.end() || !it->is_boolean()) {
    respond_error(id, "set_auto_retry", "缺少布尔参数 enabled");
    return;
  }
  loop_.options().auto_retry = it->get<bool>();
  respond(id, "set_auto_retry", Json{{"enabled", loop_.options().auto_retry}});
}

void Server::cmd_abort_retry(const std::string& id) {
  loop_.abort_retry();
  respond(id, "abort_retry", Json::object());
}

void Server::cmd_set_steering_mode(const Json& command, const std::string& id) {
  const std::string mode = command.value("mode", "");
  if (mode == "all") {
    loop_.set_steering_mode(agent::QueueMode::All);
  } else if (mode == "one-at-a-time") {
    loop_.set_steering_mode(agent::QueueMode::OneAtATime);
  } else {
    respond_error(id, "set_steering_mode", "mode 必须是 all 或 one-at-a-time");
    return;
  }
  respond(id, "set_steering_mode", Json::object());
}

void Server::cmd_set_follow_up_mode(const Json& command, const std::string& id) {
  const std::string mode = command.value("mode", "");
  if (mode == "all") {
    loop_.set_follow_up_mode(agent::QueueMode::All);
  } else if (mode == "one-at-a-time") {
    loop_.set_follow_up_mode(agent::QueueMode::OneAtATime);
  } else {
    respond_error(id, "set_follow_up_mode", "mode 必须是 all 或 one-at-a-time");
    return;
  }
  respond(id, "set_follow_up_mode", Json::object());
}

void Server::cmd_get_plugins(const std::string& id) {
  if (!plugin_control_.snapshot) {
    respond(id, "get_plugins", Json{{"plugins", Json::array()},
                                    {"hooks", Json::array()},
                                    {"droppedEvents", 0}});
    return;
  }
  respond(id, "get_plugins", plugin_control_.snapshot());
}

void Server::cmd_get_commands(const std::string& id) {
  Json commands = Json::array();
  for (const auto& template_ : resources_.templates) {
    commands.push_back(Json{{"name", template_.name},
                            {"description", template_.description},
                            {"source", "prompt"},
                            {"sourceInfo", Json{{"path", pi::fs::to_utf8(template_.file_path)},
                                                {"source", "local"},
                                                {"scope", "user"},
                                                {"origin", "top-level"}}}});
  }
  for (const auto& skill : resources_.skills) {
    commands.push_back(Json{{"name", "skill:" + skill.name},
                            {"description", skill.description},
                            {"source", "skill"},
                            {"sourceInfo", Json{{"path", pi::fs::to_utf8(skill.file_path)},
                                                {"source", "local"},
                                                {"scope", "user"},
                                                {"origin", "top-level"}}}});
  }
  if (plugin_control_.commands) {
    for (auto& command : plugin_control_.commands()) {
      commands.push_back(std::move(command));
    }
  }
  for (const auto& prompt : resources_.mcp_prompts) {
    commands.push_back(Json{{"name", prompt.command},
                            {"description", prompt.description},
                            {"source", "mcp"},
                            {"sourceInfo", Json{{"server", prompt.server},
                                                {"prompt", prompt.name},
                                                {"source", "mcp"},
                                                {"scope", "user"},
                                                {"origin", "top-level"}}}});
  }
  respond(id, "get_commands", Json{{"commands", std::move(commands)}});
}

bool Server::request_permission(const std::string& tool, const agent::Json& args,
                                const std::string& reason, const std::atomic_bool* abort) {
  const std::string request_id = "perm-" + std::to_string(++next_permission_id_);
  {
    std::lock_guard lock(permission_mutex_);
    permission_id_ = request_id;
    permission_pending_ = true;
    permission_answer_ = false;
  }
  write(agent::Json{{"type", "permission_request"},
                    {"id", request_id},
                    {"tool", tool},
                    {"args", args},
                    {"reason", reason}});

  std::unique_lock lock(permission_mutex_);
  while (permission_pending_) {
    if (abort != nullptr && abort->load(std::memory_order_relaxed)) {
      break;
    }
    permission_cv_.wait_for(lock, std::chrono::milliseconds(50));
  }
  const bool allowed = permission_answer_;
  permission_pending_ = false;
  permission_answer_ = false;
  permission_id_.clear();
  return allowed && (abort == nullptr || !abort->load(std::memory_order_relaxed));
}

void Server::cmd_permission_response(const agent::Json& command, const std::string& id) {
  const std::string request_id = command.value("requestId", "");
  if (request_id.empty()) {
    respond_error(id, "permission_response", "缺少 requestId");
    return;
  }
  const auto allow_it = command.find("allow");
  if (allow_it == command.end() || !allow_it->is_boolean()) {
    respond_error(id, "permission_response", "缺少布尔参数 allow");
    return;
  }
  {
    std::lock_guard lock(permission_mutex_);
    if (!permission_pending_ || permission_id_ != request_id) {
      respond_error(id, "permission_response", "没有匹配的权限请求: " + request_id);
      return;
    }
    permission_answer_ = allow_it->get<bool>();
    permission_pending_ = false;
  }
  permission_cv_.notify_all();
  respond(id, "permission_response", agent::Json{{"requestId", request_id}});
}

void Server::notify_session(std::string_view event, Json payload) {
  if (session_control_.notify) {
    session_control_.notify(event, payload);
  }
}

void Server::notify_plugin_hook(const agent::Json& payload) {
  write(agent::Json{{"type", "plugin_hook"}, {"payload", payload}});
}

std::optional<Json> Server::intercept_session(std::string_view event, Json payload,
                                              std::string& error) {
  if (!session_control_.intercept) {
    return payload;
  }
  return session_control_.intercept(event, payload, error);
}

Result<Json> Server::handle_ui_request(const Json& request) {
  const std::string request_id = "ui-" + std::to_string(++next_ui_id_);
  {
    std::lock_guard lock(ui_mutex_);
    ui_id_ = request_id;
    ui_pending_ = true;
    ui_answer_ = agent::Json::object();
  }
  Json event = agent::Json::object();
  event["type"] = "extension_ui_request";
  event["id"] = request_id;
  event["kind"] = request.value("kind", "");
  for (const auto* key : {"title", "text", "items", "value"}) {
    if (request.contains(key)) {
      event[key] = request[key];
    }
  }
  write(std::move(event));

  std::unique_lock lock(ui_mutex_);
  while (ui_pending_) {
    // 主线程可能正阻塞在 cmd_abort/shutdown 里等 busy_ 清零；若这里只等
    // extension_ui_response，abort 就永远没有机会被处理（死锁）。
    if (loop_.abort_requested()) {
      ui_pending_ = false;
      ui_answer_ = fail("已中止");
      break;
    }
    ui_cv_.wait_for(lock, std::chrono::milliseconds(50));
  }
  Result<Json> answer = std::move(ui_answer_);
  ui_answer_ = Json::object();
  ui_id_.clear();
  return answer;
}

void Server::cmd_extension_ui_response(const Json& command, const std::string& id) {
  const std::string request_id = command.value("requestId", "");
  if (request_id.empty()) {
    respond_error(id, "extension_ui_response", "缺少 requestId");
    return;
  }
  {
    std::lock_guard lock(ui_mutex_);
    if (!ui_pending_ || ui_id_ != request_id) {
      respond_error(id, "extension_ui_response", "没有匹配的 UI 请求: " + request_id);
      return;
    }
    const bool cancelled = command.value("cancelled", false);
    if (cancelled) {
      ui_answer_ = fail("用户取消");
    } else if (command.contains("value")) {
      ui_answer_ = command["value"];
    } else {
      ui_answer_ = Json::object();
    }
    ui_pending_ = false;
  }
  ui_cv_.notify_all();
  respond(id, "extension_ui_response", Json{{"requestId", request_id}});
}

void Server::start_worker(std::string message) {
  worker_ = std::thread(
      [this, message = std::move(message)]() mutable { run_worker(std::move(message)); });
}

void Server::run_worker(std::string message) {
  auto result = loop_.run(std::move(message), [this](const agent::AgentEvent& event) {
    write(agent::agent_event_to_json(event));
  });

  // 被中止时未消费的排队消息放回队列，下一轮继续（与 pi 的 abort 语义一致）。
  for (auto& text : result.pending_steering) {
    loop_.steer(std::move(text));
  }
  for (auto& text : result.pending_follow_up) {
    loop_.follow_up(std::move(text));
  }

  Json settled = Json::object();
  settled["type"] = "agent_settled";
  settled["aborted"] = result.aborted;
  if (!result.error.empty()) {
    settled["error"] = result.error;
  }
  write(std::move(settled));

  {
    std::lock_guard lock(state_mutex_);
    busy_.store(false, std::memory_order_relaxed);
  }
  idle_cv_.notify_all();
}

} // namespace pi::rpc
