#include "agent/tool_runtime.hpp"

#include <chrono>
#include <future>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace pi::agent {

namespace {

constexpr int kMaxNestedCalls = 256;
constexpr int kMaxNestedDepth = 8;
constexpr std::size_t kMaxNestedArgsPerCall = 8 * 1024;
constexpr std::size_t kMaxNestedArgsTotal = 32 * 1024;
constexpr std::size_t kMaxNestedErrorChars = 500;

struct NestedCallState {
  ToolContext context;
  int depth = 0;
  int calls = 0;
  std::size_t argument_bytes = 0;
  bool complete = true;
  Json records = Json::array();
  std::string id_prefix;
};

thread_local NestedCallState* g_nested_calls = nullptr;

std::string clip_error(std::string text) {
  if (text.size() > kMaxNestedErrorChars) {
    text.resize(kMaxNestedErrorChars);
    text += "...";
  }
  return text;
}

void emit_event(const AgentEventCallback& callback, const AgentEvent& event) {
  if (callback) {
    callback(event);
  }
}

} // namespace

ToolRuntime::ToolRuntime(ToolRegistry& tools, AgentOptions& options, std::atomic_bool& abort)
    : tools_(tools), options_(options), abort_(abort) {}

ToolResult ToolRuntime::execute_tool(const provider::ToolCall& call, const Json& arguments,
                                   const ToolContext& context,
                                   const ToolUpdateCallback& on_update) {
  if (arguments.contains("__raw")) {
    return ToolResult{"工具参数不是合法 JSON: " + call.arguments, true, Json::object()};
  }

  Tool* tool = tools_.find(call.name);
  if (tool == nullptr) {
    return ToolResult{"未知工具: " + call.name, true, Json::object()};
  }

  NestedCallState state;
  state.id_prefix = call.id;
  state.context = context;
  state.context.execute_tool = [this](const std::string& name, const Json& nested_arguments,
                                      const ToolUpdateCallback& nested_update) {
    return execute_nested_tool(name, nested_arguments, nested_update);
  };

  NestedCallState* previous = g_nested_calls;
  g_nested_calls = &state;
  const auto started = std::chrono::steady_clock::now();
  ToolResult result;
  try {
    result = tool->execute_with_updates(arguments, state.context, on_update);
  } catch (const std::exception& e) {
    result = ToolResult{std::string{"工具执行异常: "} + e.what(), true, Json::object()};
  }
  g_nested_calls = previous;
  result.duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - started)
                           .count();

  if (!state.records.empty() || !state.complete) {
    result.nested_calls =
        Json{{"calls", std::move(state.records)}, {"complete", state.complete}};
  }
  return result;
}

ToolResult ToolRuntime::execute_nested_tool(const std::string& name, const Json& arguments,
                                          const ToolUpdateCallback& on_update) {
  NestedCallState* state = g_nested_calls;
  if (state == nullptr) {
    return ToolResult{"嵌套工具调用只能发生在工具执行线程内", true, Json::object()};
  }
  if (abort_.load(std::memory_order_relaxed)) {
    return ToolResult{"已中止", true, Json::object()};
  }
  if (state->depth >= kMaxNestedDepth) {
    state->complete = false;
    return ToolResult{"嵌套工具调用超过最大深度 " + std::to_string(kMaxNestedDepth), true,
                      Json::object()};
  }
  if (state->calls >= kMaxNestedCalls) {
    state->complete = false;
    return ToolResult{"嵌套工具调用超过最大次数 " + std::to_string(kMaxNestedCalls), true,
                      Json::object()};
  }

  const int index = state->calls++;
  Json record = Json::object();
  record["id"] = state->id_prefix + "_n" + std::to_string(index + 1);
  record["name"] = name;
  record["status"] = "unfinished";
  const std::size_t argument_bytes = arguments.dump().size();
  if (argument_bytes > kMaxNestedArgsPerCall ||
      state->argument_bytes + argument_bytes > kMaxNestedArgsTotal) {
    state->complete = false;
    record["argumentsBytes"] = argument_bytes;
  } else {
    record["arguments"] = arguments;
    state->argument_bytes += argument_bytes;
  }
  state->records.push_back(std::move(record));

  const auto started = std::chrono::steady_clock::now();
  ++state->depth;

  ToolResult result;
  Tool* tool = tools_.find(name);
  std::string denial;
  bool executed = false;
  if (tool == nullptr) {
    result = ToolResult{"未知工具: " + name, true, Json::object()};
  } else if (tool_denied_by_permission(name, arguments, denial)) {
    result = ToolResult{std::move(denial), true, Json::object()};
  } else {
    std::optional<std::string> denied;
    if (options_.before_tool) {
      denied = options_.before_tool(name, arguments);
    }
    if (denied) {
      result = ToolResult{*denied, true, Json::object()};
    } else {
      executed = true;
      try {
        result = tool->execute_with_updates(arguments, state->context, on_update);
      } catch (const std::exception& e) {
        result = ToolResult{std::string{"工具执行异常: "} + e.what(), true, Json::object()};
      }
    }
  }

  --state->depth;

  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - started)
                           .count();
  Json& stored = state->records[static_cast<std::size_t>(index)];
  stored["status"] = result.is_error ? "error" : "ok";
  stored["durationMs"] = static_cast<std::int64_t>(elapsed);
  if (result.is_error && !result.text.empty()) {
    stored["error"] = clip_error(result.text);
  }
  if (options_.after_tool && executed) {
    options_.after_tool(name, arguments, result);
  }
  return result;
}

bool ToolRuntime::tool_denied_by_permission(const std::string& tool, const Json& arguments,
                                          std::string& reason) {
  std::string matched;
  const PermissionMode mode = options_.permission.resolve(tool, &matched);
  if (mode == PermissionMode::Allow) {
    return false;
  }
  if (mode == PermissionMode::Deny) {
    reason = "权限策略拒绝了工具调用: " + tool;
    if (!matched.empty()) {
      reason += "（规则 " + matched + "）";
    }
    return true;
  }
  reason = "需要确认工具调用: " + tool;
  if (!options_.confirm_tool) {
    reason += "（当前模式不支持交互确认，已拒绝）";
    return true;
  }
  if (!options_.confirm_tool(tool, arguments, reason, &abort_)) {
    reason = "用户拒绝了工具调用: " + tool;
    return true;
  }
  return false;
}

void ToolRuntime::emit_tool_start(const provider::ToolCall& call, const Json& arguments, int turn,
                                const AgentEventCallback& on_event) {
  AgentEvent event;
  event.kind = AgentEvent::Kind::ToolStart;
  event.turn = turn;
  event.tool_call_id = call.id;
  event.tool_name = call.name;
  event.tool_arguments = arguments;
  emit_event(on_event, event);
}

void ToolRuntime::skip_remaining_tools(const std::vector<provider::ToolCall>& calls, std::size_t from,
                                     const std::string& reason,
                                     const AgentEventCallback& on_event) {
  (void)on_event;
  for (std::size_t i = from; i < calls.size(); ++i) {
    append_result_(calls[i], ToolResult{reason, true, Json::object()});
  }
}

void ToolRuntime::execute_batch(const std::vector<provider::ToolCall>& calls,
                                const ToolContext& context, int turn,
                                const AgentEventCallback& on_event,
                                const AppendResult& append_result,
                                InterruptCheck steering_waiting) {
  append_result_ = append_result;
  steering_waiting_ = std::move(steering_waiting);
  (void)on_event;
  if (options_.tool_execution == ToolExecutionMode::Parallel && calls.size() > 1) {
    bool all_parallel = true;
    for (const auto& call : calls) {
      const Tool* tool = tools_.find(call.name);
      if (tool == nullptr || tool->execution_mode() != ToolExecutionMode::Parallel) {
        all_parallel = false;
        break;
      }
    }
    if (all_parallel) {
      execute_batch_parallel(calls, context, turn, on_event);
      return;
    }
  }
  execute_batch_sequential(calls, context, turn, on_event);
}

void ToolRuntime::execute_batch_sequential(const std::vector<provider::ToolCall>& calls,
                                              const ToolContext& context, int turn,
                                              const AgentEventCallback& on_event) {
  for (std::size_t i = 0; i < calls.size(); ++i) {
    // 每个工具前检查 abort/steering；未执行的调用补错误结果。
    const bool aborted = abort_.load(std::memory_order_relaxed);
    if (aborted || steering_waiting_()) {
      const std::string reason = aborted ? "已中止" : "被 steering 中断";
      skip_remaining_tools(calls, i, reason, on_event);
      return;
    }

    const auto& call = calls[i];
    Json arguments = call.parsed_arguments();
    emit_tool_start(call, arguments, turn, on_event);

    if (options_.intercept_tool) {
      if (const auto denied = options_.intercept_tool(call.name, arguments)) {
        append_result_(call, ToolResult{*denied, true, Json::object()});
        continue;
      }
    }

    std::string permission_reason;
    if (tool_denied_by_permission(call.name, arguments, permission_reason)) {
      append_result_(call, ToolResult{permission_reason, true, Json::object()});
      continue;
    }

    if (options_.before_tool) {
      if (const auto denied = options_.before_tool(call.name, arguments)) {
        append_result_(call, ToolResult{*denied, true, Json::object()});
        continue;
      }
    }

    const auto on_update = [&](std::string_view chunk) {
      AgentEvent event;
      event.kind = AgentEvent::Kind::ToolUpdate;
      event.turn = turn;
      event.tool_call_id = call.id;
      event.tool_name = call.name;
      event.text = std::string{chunk};
      emit_event(on_event, event);
    };
    const ToolResult tool_result = execute_tool(call, arguments, context, on_update);
    if (options_.after_tool) {
      options_.after_tool(call.name, arguments, tool_result);
    }
    append_result_(call, tool_result);
  }
}

void ToolRuntime::execute_batch_parallel(const std::vector<provider::ToolCall>& calls,
                                            const ToolContext& context, int turn,
                                            const AgentEventCallback& on_event) {
  struct PendingCall {
    const provider::ToolCall* call = nullptr;
    Json arguments = Json::object();
    bool ready = false;
    bool denied = false;
    std::string denial;
    std::future<ToolResult> future;
  };

  std::vector<PendingCall> pending;
  pending.reserve(calls.size());

  // 并发批只在派发前检查一次 abort/steering；准备阶段不再中途放弃，
  // 否则已准备但未执行的调用会缺少 toolResult。
  if (const bool aborted = abort_.load(std::memory_order_relaxed); aborted || steering_waiting_()) {
    const std::string reason = aborted ? "已中止" : "被 steering 中断";
    skip_remaining_tools(calls, 0, reason, on_event);
    return;
  }

  // 阶段一：顺序准备（参数解析 + before hook），与串行模式的对外语义一致。
  for (const auto& call : calls) {
    PendingCall& item = pending.emplace_back();
    item.call = &call;
    item.arguments = call.parsed_arguments();
    emit_tool_start(call, item.arguments, turn, on_event);

    if (options_.intercept_tool) {
      if (const auto denied = options_.intercept_tool(call.name, item.arguments)) {
        item.denied = true;
        item.denial = *denied;
        continue;
      }
    }

    std::string permission_reason;
    if (tool_denied_by_permission(call.name, item.arguments, permission_reason)) {
      item.denied = true;
      item.denial = permission_reason;
      continue;
    }

    if (options_.before_tool) {
      if (const auto denied = options_.before_tool(call.name, item.arguments)) {
        item.denied = true;
        item.denial = *denied;
        continue;
      }
    }
    item.ready = true;
  }

  // 阶段二：并发执行。超出线程数的任务由 std::async 自行排队。
  for (auto& item : pending) {
    if (!item.ready) {
      continue;
    }
    const provider::ToolCall* call = item.call;
    Json arguments = item.arguments;
    try {
      item.future =
          std::async(std::launch::async, [this, call, arguments = std::move(arguments), context]() {
            return execute_tool(*call, arguments, context);
          });
    } catch (const std::exception& e) {
      // 线程创建失败等：把该调用转成错误结果，不让整批丢失。
      item.ready = false;
      item.denied = true;
      item.denial = std::string{"工具调度失败: "} + e.what();
    }
  }

  // 阶段三：按原始顺序收尾，保证 toolResult 顺序与 assistant 的 toolCall 顺序一致。
  for (auto& item : pending) {
    if (item.denied) {
      append_result_(*item.call, ToolResult{item.denial, true, Json::object()});
      continue;
    }
    if (!item.ready) {
      continue;
    }
    ToolResult tool_result = item.future.get();
    if (options_.after_tool) {
      options_.after_tool(item.call->name, item.arguments, tool_result);
    }
    append_result_(*item.call, std::move(tool_result));
  }
}


} // namespace pi::agent
