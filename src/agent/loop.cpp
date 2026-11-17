#include "agent/loop.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <future>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

namespace pi::agent {

namespace {

Json make_user_message(const std::string& text, const std::vector<Json>& images = {}) {
  Json content = Json::array();
  Json block = Json::object();
  block["type"] = "text";
  block["text"] = text;
  content.push_back(std::move(block));
  for (const auto& image : images) {
    content.push_back(image);
  }

  Json message = Json::object();
  message["role"] = "user";
  message["content"] = std::move(content);
  message["timestamp"] = session::epoch_millis_now();
  return message;
}

Json make_tool_message(const provider::ToolCall& call, const ToolResult& result) {
  Json content = Json::array();
  if (!result.content.empty()) {
    for (const auto& block : result.content) {
      content.push_back(block);
    }
  } else {
    Json block = Json::object();
    block["type"] = "text";
    block["text"] = result.text;
    content.push_back(std::move(block));
  }

  Json message = Json::object();
  message["role"] = "toolResult";
  message["toolCallId"] = call.id;
  message["toolName"] = call.name;
  message["content"] = std::move(content);
  message["isError"] = result.is_error;
  if (!result.details.empty()) {
    message["details"] = result.details;
  }
  if (!result.nested_calls.empty() && result.nested_calls.contains("calls")) {
    message["nestedCalls"] = result.nested_calls;
  }
  if (result.duration_ms >= 0) {
    message["durationMs"] = result.duration_ms;
  }
  message["timestamp"] = session::epoch_millis_now();
  return message;
}

void emit(const AgentEventCallback& callback, const AgentEvent& event) {
  if (callback) {
    callback(event);
  }
}

// 嵌套工具调用的限制与记录（对齐 pi 的量级）。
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

// 每个工具执行线程各自一份；嵌套调用只允许发生在当前工具的执行线程。
thread_local NestedCallState* g_nested_calls = nullptr;

std::string clip_error(std::string text) {
  if (text.size() > kMaxNestedErrorChars) {
    text.resize(kMaxNestedErrorChars);
    text += "...";
  }
  return text;
}

AgentEvent agent_end_event(std::string reason, std::string error) {
  AgentEvent event;
  event.kind = AgentEvent::Kind::AgentEnd;
  event.reason = std::move(reason);
  event.error = std::move(error);
  return event;
}

} // namespace

AgentLoop::AgentLoop(provider::Provider& provider, session::Session& session, ToolRegistry& tools,
                     AgentOptions options)
    : provider_(provider), session_(session), tools_(tools), options_(std::move(options)),
      cache_warmer_(provider) {
  cache_warmer_.set_on_warmed([this](const context::CacheWarmingOutcome& outcome) {
    if (!outcome.warmed || cache_provider_.empty() || cache_model_.empty()) {
      return;
    }
    try {
      session_.append_usage("cache_warm", cache_provider_, cache_model_,
                            provider::usage_to_json(outcome.usage));
    } catch (const std::exception&) {
      // usage 记录失败不应影响主流程。
    }
  });
}

QueueMode queue_mode_from_string(std::string_view value) {
  return value == "all" ? QueueMode::All : QueueMode::OneAtATime;
}

void AgentLoop::steer(std::string text) {  std::lock_guard lock(mutex_);
  steering_.push_back(std::move(text));
}

void AgentLoop::follow_up(std::string text) {
  std::lock_guard lock(mutex_);
  follow_up_.push_back(std::move(text));
}

void AgentLoop::abort() {
  abort_.store(true, std::memory_order_relaxed);
}

void AgentLoop::abort_retry() {
  abort_retry_.store(true, std::memory_order_relaxed);
}

void AgentLoop::clear_abort() {
  abort_.store(false, std::memory_order_relaxed);
}

QueuedMessages AgentLoop::clear_queue() {
  std::lock_guard lock(mutex_);
  QueuedMessages out;
  out.steering.swap(steering_);
  out.follow_up.swap(follow_up_);
  return out;
}

std::size_t AgentLoop::queued_count() const {
  std::lock_guard lock(mutex_);
  return steering_.size() + follow_up_.size();
}

std::vector<std::string> AgentLoop::take_steering() {
  std::lock_guard lock(mutex_);
  std::vector<std::string> out;
  if (steering_mode_ == QueueMode::OneAtATime) {
    if (!steering_.empty()) {
      out.push_back(std::move(steering_.front()));
      steering_.erase(steering_.begin());
    }
    return out;
  }
  out.swap(steering_);
  return out;
}

std::vector<std::string> AgentLoop::take_follow_up() {
  std::lock_guard lock(mutex_);
  std::vector<std::string> out;
  if (follow_up_mode_ == QueueMode::OneAtATime) {
    if (!follow_up_.empty()) {
      out.push_back(std::move(follow_up_.front()));
      follow_up_.erase(follow_up_.begin());
    }
    return out;
  }
  out.swap(follow_up_);
  return out;
}

void AgentLoop::set_steering_mode(QueueMode mode) {
  std::lock_guard lock(mutex_);
  steering_mode_ = mode;
}

void AgentLoop::set_follow_up_mode(QueueMode mode) {
  std::lock_guard lock(mutex_);
  follow_up_mode_ = mode;
}

QueueMode AgentLoop::steering_mode() const {
  std::lock_guard lock(mutex_);
  return steering_mode_;
}

QueueMode AgentLoop::follow_up_mode() const {
  std::lock_guard lock(mutex_);
  return follow_up_mode_;
}

bool AgentLoop::has_steering() {
  std::lock_guard lock(mutex_);
  return !steering_.empty();
}

namespace {

constexpr std::string_view kCompactionPrefix =
    "The conversation history before this point was compacted into the following summary:\n\n"
    "<summary>\n";
constexpr std::string_view kCompactionSuffix = "\n</summary>";
constexpr std::string_view kBranchSummaryPrefix =
    "The following is a summary of a branch that this conversation came back from:\n\n"
    "<summary>\n";
constexpr std::string_view kBranchSummarySuffix = "\n</summary>";

bool looks_like_context_overflow(std::string_view message) {
  std::string text{message};
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  for (const std::string_view needle :
       {"maximum context", "context length", "context window", "context_length_exceeded",
        "too many tokens", "reduce the length", "prompt is too long", "input is too long"}) {
    if (text.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

} // namespace

CompactionOutcome AgentLoop::compact(std::string custom_instructions, AgentEventCallback on_event) {
  cancel_cache_warming();
  const CompactionOutcome outcome = compact_internal("manual", custom_instructions, on_event);
  return outcome;
}

void AgentLoop::cancel_cache_warming() {
  cache_warmer_.cancel();
  cache_request_.reset();
  cache_prompt_tokens_ = 0;
}

void AgentLoop::arm_cache_warmer() {
  if (!cache_request_ || options_.cache_retention == provider::CacheRetention::None ||
      options_.cache_ttl_ms <= 0 || !options_.cache_warming.enabled) {
    return;
  }
  cache_warmer_.arm(*cache_request_, cache_prompt_tokens_, options_.cache_ttl_ms,
                    options_.cost_rates, options_.cache_warming);
}

std::int64_t AgentLoop::estimated_context_tokens() const {
  if (running_.load(std::memory_order_relaxed)) {
    return cached_context_tokens_.load(std::memory_order_relaxed);
  }
  const provider::ChatRequest request = build_request();
  const std::int64_t tokens =
      context::estimate_context_tokens(request.messages, request.system, request.tools).tokens;
  cached_context_tokens_.store(tokens, std::memory_order_relaxed);
  return tokens;
}

CompactionOutcome AgentLoop::compact_internal(const std::string& reason,
                                              const std::string& custom_instructions,
                                              const AgentEventCallback& on_event) {
  cancel_cache_warming();
  CompactionOutcome outcome;

  {
    AgentEvent event;
    event.kind = AgentEvent::Kind::CompactionStart;
    event.reason = reason;
    emit(on_event, event);
  }

  const provider::ChatRequest request = build_request();
  const context::ContextEstimate estimate =
      context::estimate_context_tokens(request.messages, request.system, request.tools);
  outcome.tokens_before = estimate.tokens;

  const context::CompactionResult result = context::compact_session(
      session_, provider_, options_.compaction, custom_instructions, estimate.tokens, &abort_);

  outcome.compacted = result.compacted;
  outcome.aborted = result.aborted;
  outcome.error = result.error;
  outcome.summary = result.summary;
  outcome.first_kept_entry_id = result.first_kept_entry_id;
  outcome.tokens_before = result.tokens_before;
  outcome.tokens_after = result.estimated_tokens_after;
  outcome.usage = result.usage;

  {
    AgentEvent event;
    event.kind = AgentEvent::Kind::CompactionEnd;
    event.reason = reason;
    event.aborted = result.aborted;
    event.error = result.error;
    event.summary = result.summary;
    event.first_kept_entry_id = result.first_kept_entry_id;
    event.tokens_before = result.tokens_before;
    event.tokens_after = result.estimated_tokens_after;
    event.usage = result.usage;
    emit(on_event, event);
  }
  return outcome;
}

bool AgentLoop::maybe_compact_threshold(const AgentEventCallback& on_event) {
  if (!options_.compaction.enabled) {
    return false;
  }
  const provider::ChatRequest request = build_request();
  const context::ContextEstimate estimate =
      context::estimate_context_tokens(request.messages, request.system, request.tools);
  if (!context::should_compact(options_.compaction, estimate.tokens)) {
    return false;
  }
  return compact_internal("threshold", "", on_event).compacted;
}

provider::ChatRequest AgentLoop::build_request() const {
  provider::ChatRequest request;
  request.system = options_.system;
  request.thinking = options_.thinking;
  request.effort = options_.effort;
  request.max_tokens = options_.max_tokens;

  for (const auto* entry : session_.context_path()) {
    if (entry->is("compaction")) {
      const std::string summary = entry->raw().value("summary", "");
      if (summary.empty()) {
        continue;
      }
      Json message = Json::object();
      message["role"] = "user";
      message["content"] = Json::array({Json{
          {"type", "text"},
          {"text", std::string{kCompactionPrefix} + summary + std::string{kCompactionSuffix}}}});
      message["timestamp"] = session::epoch_millis_now();
      request.messages.push_back(std::move(message));
      continue;
    }
    if (entry->is("branch_summary")) {
      const std::string summary = entry->raw().value("summary", "");
      if (summary.empty()) {
        continue;
      }
      Json message = Json::object();
      message["role"] = "user";
      message["content"] = Json::array({Json{{"type", "text"},
                                             {"text", std::string{kBranchSummaryPrefix} + summary +
                                                          std::string{kBranchSummarySuffix}}}});
      message["timestamp"] = session::epoch_millis_now();
      request.messages.push_back(std::move(message));
      continue;
    }
    if (!entry->is_message()) {
      continue;
    }
    // system prompt 通过 request.system 发送；会话里的 system 消息用于回放/迁移。
    if (entry->message().role() == "system") {
      continue;
    }
    request.messages.push_back(entry->message().raw());
  }
  request.tools = tools_.specs();
  request.cache_retention = options_.cache_retention;
  return request;
}

void AgentLoop::append_user_message(const std::string& text, const AgentEventCallback& on_event,
                                    const std::vector<Json>& images) {
  Json message = make_user_message(text, images);
  session_.append_message(message);

  AgentEvent event;
  event.kind = AgentEvent::Kind::MessageEnd;
  event.message = message;
  emit(on_event, event);
}

void AgentLoop::append_tool_result(const provider::ToolCall& call, const ToolResult& result,
                                   const AgentEventCallback& on_event) {
  Json message = make_tool_message(call, result);
  session_.append_message(message);

  AgentEvent event;
  event.kind = AgentEvent::Kind::ToolEnd;
  event.tool_call_id = call.id;
  event.tool_name = call.name;
  event.tool_message = message;
  emit(on_event, event);
}

ToolResult AgentLoop::execute_tool(const provider::ToolCall& call, const Json& arguments,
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

ToolResult AgentLoop::execute_nested_tool(const std::string& name, const Json& arguments,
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

bool AgentLoop::tool_denied_by_permission(const std::string& tool, const Json& arguments,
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

void AgentLoop::emit_tool_start(const provider::ToolCall& call, const Json& arguments, int turn,
                                const AgentEventCallback& on_event) {
  AgentEvent event;
  event.kind = AgentEvent::Kind::ToolStart;
  event.turn = turn;
  event.tool_call_id = call.id;
  event.tool_name = call.name;
  event.tool_arguments = arguments;
  emit(on_event, event);
}

void AgentLoop::skip_remaining_tools(const std::vector<provider::ToolCall>& calls, std::size_t from,
                                     const std::string& reason,
                                     const AgentEventCallback& on_event) {
  for (std::size_t i = from; i < calls.size(); ++i) {
    append_tool_result(calls[i], ToolResult{reason, true, Json::object()}, on_event);
  }
}

void AgentLoop::execute_tool_batch(const std::vector<provider::ToolCall>& calls,
                                   const ToolContext& context, int turn,
                                   const AgentEventCallback& on_event) {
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
      execute_tool_batch_parallel(calls, context, turn, on_event);
      return;
    }
  }
  execute_tool_batch_sequential(calls, context, turn, on_event);
}

void AgentLoop::execute_tool_batch_sequential(const std::vector<provider::ToolCall>& calls,
                                              const ToolContext& context, int turn,
                                              const AgentEventCallback& on_event) {
  for (std::size_t i = 0; i < calls.size(); ++i) {
    // 每个工具前检查 abort/steering；未执行的调用补错误结果。
    const bool aborted = abort_.load(std::memory_order_relaxed);
    if (aborted || has_steering()) {
      const std::string reason = aborted ? "已中止" : "被 steering 中断";
      skip_remaining_tools(calls, i, reason, on_event);
      return;
    }

    const auto& call = calls[i];
    const Json arguments = call.parsed_arguments();
    emit_tool_start(call, arguments, turn, on_event);

    std::string permission_reason;
    if (tool_denied_by_permission(call.name, arguments, permission_reason)) {
      append_tool_result(call, ToolResult{permission_reason, true, Json::object()}, on_event);
      continue;
    }

    if (options_.before_tool) {
      if (const auto denied = options_.before_tool(call.name, arguments)) {
        append_tool_result(call, ToolResult{*denied, true, Json::object()}, on_event);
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
      emit(on_event, event);
    };
    const ToolResult tool_result = execute_tool(call, arguments, context, on_update);
    if (options_.after_tool) {
      options_.after_tool(call.name, arguments, tool_result);
    }
    append_tool_result(call, tool_result, on_event);
  }
}

void AgentLoop::execute_tool_batch_parallel(const std::vector<provider::ToolCall>& calls,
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
  if (const bool aborted = abort_.load(std::memory_order_relaxed); aborted || has_steering()) {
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
      append_tool_result(*item.call, ToolResult{item.denial, true, Json::object()}, on_event);
      continue;
    }
    if (!item.ready) {
      continue;
    }
    ToolResult tool_result = item.future.get();
    if (options_.after_tool) {
      options_.after_tool(item.call->name, item.arguments, tool_result);
    }
    append_tool_result(*item.call, std::move(tool_result), on_event);
  }
}

RunResult AgentLoop::run(std::string user_text, AgentEventCallback on_event,
                         const std::vector<Json>& images) {
  {
    AgentEvent event;
    event.kind = AgentEvent::Kind::AgentStart;
    emit(on_event, event);
  }
  if (!images.empty() && !options_.supports_images) {
    RunResult result;
    result.error = "当前模型不支持图片输入";
    emit(on_event, agent_end_event("error", result.error));
    return result;
  }
  cancel_cache_warming();
  abort_retry_.store(false, std::memory_order_relaxed);
  append_user_message(user_text, on_event, images);
  running_.store(true, std::memory_order_relaxed);
  RunResult result = run_loop(on_event);
  running_.store(false, std::memory_order_relaxed);
  if (!result.aborted) {
    arm_cache_warmer();
  }
  return result;
}

RunResult AgentLoop::continue_run(AgentEventCallback on_event) {
  {
    AgentEvent event;
    event.kind = AgentEvent::Kind::AgentStart;
    emit(on_event, event);
  }
  cancel_cache_warming();
  abort_retry_.store(false, std::memory_order_relaxed);
  running_.store(true, std::memory_order_relaxed);
  RunResult result = run_loop(on_event);
  running_.store(false, std::memory_order_relaxed);
  if (!result.aborted) {
    arm_cache_warmer();
  }
  return result;
}

RunResult AgentLoop::run_loop(const AgentEventCallback& on_event) {
  RunResult result;

  if (abort_.load(std::memory_order_relaxed)) {
    result.aborted = true;
    result.pending_steering = take_steering();
    result.pending_follow_up = take_follow_up();
    emit(on_event, agent_end_event("aborted", ""));
    return result;
  }

  ToolContext context;
  context.cwd = options_.cwd.empty() ? std::filesystem::current_path() : options_.cwd;
  context.abort = &abort_;
  context.sandbox = options_.sandbox;
  context.registry = &tools_;
  context.on_tools_changed = options_.on_tools_changed;

  bool overflow_recovered = false;

  for (int turn = 0; options_.max_turns <= 0 || turn < options_.max_turns; ++turn) {
    result.turns = turn + 1;

    if (abort_.load(std::memory_order_relaxed)) {
      result.aborted = true;
      break;
    }

    // 请求前先落盘所有排队中的 steering。
    for (const auto& text : take_steering()) {
      append_user_message(text, on_event);
    }

    // 上下文接近阈值时先压缩，再发起请求。
    if (maybe_compact_threshold(on_event) && abort_.load()) {
      result.aborted = true;
      break;
    }

    {
      AgentEvent event;
      event.kind = AgentEvent::Kind::TurnStart;
      event.turn = turn;
      emit(on_event, event);
    }

    const provider::ChatRequest request = build_request();
    cached_context_tokens_.store(
        context::estimate_context_tokens(request.messages, request.system, request.tools).tokens,
        std::memory_order_relaxed);

    {
      AgentEvent event;
      event.kind = AgentEvent::Kind::MessageStart;
      event.turn = turn;
      event.message = Json{{"role", "assistant"}, {"content", Json::array()}};
      emit(on_event, event);
    }

    provider::ChatResult reply;
    int retry_attempt = 0;
    bool restart_turn = false;
    while (true) {
      bool streamed = false;
      cache_warmer_.cancel();
      try {
        reply = provider_.chat(
            request,
            [&on_event, turn, &streamed](const provider::StreamEvent& stream_event) {
              AgentEvent event;
              event.kind = AgentEvent::Kind::MessageDelta;
              event.turn = turn;
              switch (stream_event.kind) {
              case provider::StreamEvent::Kind::TextDelta:
                streamed = true;
                event.channel = "text";
                event.text = stream_event.text;
                break;
              case provider::StreamEvent::Kind::ThinkingDelta:
                streamed = true;
                event.channel = "thinking";
                event.text = stream_event.text;
                break;
              case provider::StreamEvent::Kind::ToolCallDelta:
                streamed = true;
                event.channel = "tool";
                event.tool_call_id = stream_event.tool_id;
                event.tool_name = stream_event.tool_name;
                event.text = stream_event.arguments_delta;
                break;
              case provider::StreamEvent::Kind::Stop:
              case provider::StreamEvent::Kind::Error:
                return;
              }
              emit(on_event, event);
            },
            &abort_);
        break;
      } catch (const std::exception& e) {
        if (abort_.load(std::memory_order_relaxed)) {
          result.aborted = true;
          result.pending_steering = take_steering();
          result.pending_follow_up = take_follow_up();
          emit(on_event, agent_end_event("aborted", ""));
          return result;
        }
        // 上下文溢出：压缩后重试同一轮一次。
        if (!overflow_recovered && options_.compaction.enabled &&
            looks_like_context_overflow(e.what())) {
          overflow_recovered = true;
          if (compact_internal("overflow", "", on_event).compacted) {
            restart_turn = true;
            break;
          }
        }
        // provider 内部重试耗尽后，agent 级自动重试（仅限尚未输出内容）。
        if (!streamed && options_.auto_retry && retry_attempt < options_.auto_retry_max &&
            !abort_retry_.load(std::memory_order_relaxed)) {
          ++retry_attempt;
          std::int64_t delay = options_.auto_retry_base_ms;
          for (int i = 1; i < retry_attempt; ++i) {
            delay = std::min(delay * 2, options_.auto_retry_max_delay_ms);
          }
          {
            AgentEvent event;
            event.kind = AgentEvent::Kind::AutoRetryStart;
            event.turn = turn;
            event.retry_attempt = retry_attempt;
            event.retry_delay_ms = delay;
            event.error = e.what();
            emit(on_event, event);
          }
          bool wait_cancelled = false;
          const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay);
          while (std::chrono::steady_clock::now() < deadline) {
            if (abort_.load(std::memory_order_relaxed) ||
                abort_retry_.load(std::memory_order_relaxed)) {
              wait_cancelled = true;
              break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
          }
          {
            AgentEvent event;
            event.kind = AgentEvent::Kind::AutoRetryEnd;
            event.turn = turn;
            event.retry_attempt = retry_attempt;
            event.retry_delay_ms = delay;
            event.aborted = wait_cancelled;
            emit(on_event, event);
          }
          if (!wait_cancelled) {
            continue;
          }
          if (abort_.load(std::memory_order_relaxed)) {
            result.aborted = true;
            result.pending_steering = take_steering();
            result.pending_follow_up = take_follow_up();
            emit(on_event, agent_end_event("aborted", ""));
            return result;
          }
          result.error = std::string{e.what()} + "（自动重试已取消）";
          result.pending_steering = take_steering();
          result.pending_follow_up = take_follow_up();
          emit(on_event, agent_end_event("error", result.error));
          return result;
        }
        result.error = e.what();
        result.pending_steering = take_steering();
        result.pending_follow_up = take_follow_up();
        emit(on_event, agent_end_event("error", result.error));
        return result;
      }
    }
    if (restart_turn) {
      --turn;
      continue;
    }

    provider::apply_cost(reply.usage, options_.cost_rates);
    cache_request_ = request;
    cache_prompt_tokens_ =
        reply.usage.input_tokens + reply.usage.cache_read_tokens + reply.usage.cache_write_tokens;
    cache_provider_ = reply.provider;
    cache_model_ = reply.model;
    Json assistant_message = reply.to_session_message(session::epoch_millis_now());
    session_.append_message(assistant_message);

    {
      AgentEvent event;
      event.kind = AgentEvent::Kind::MessageEnd;
      event.turn = turn;
      event.message = assistant_message;
      emit(on_event, event);
    }

    // 输出被截断且没有工具调用：压缩后重试一次。
    if (reply.stop_reason == "length" && reply.tool_calls.empty() && !overflow_recovered &&
        options_.compaction.enabled) {
      overflow_recovered = true;
      if (compact_internal("overflow", "", on_event).compacted) {
        --turn;
        continue;
      }
    }

    if (abort_.load(std::memory_order_relaxed) || reply.stop_reason == "aborted") {
      result.aborted = true;
      break;
    }

    // 没有工具调用：本轮结束。steering 优先开下一轮，其次 follow-up。
    if (reply.tool_calls.empty()) {
      if (has_steering()) {
        continue; // 下一轮开头统一落盘 steering
      }
      auto follow_ups = take_follow_up();
      if (follow_ups.empty()) {
        result.completed = true;
        break;
      }
      for (const auto& text : follow_ups) {
        append_user_message(text, on_event);
      }
      continue;
    }

    execute_tool_batch(reply.tool_calls, context, turn, on_event);

    if (abort_.load(std::memory_order_relaxed)) {
      result.aborted = true;
      break;
    }

    // steering 在工具执行期间到达：追加后进入下一轮。
    for (const auto& text : take_steering()) {
      append_user_message(text, on_event);
    }
  }

  if (!result.completed && !result.aborted && result.error.empty()) {
    result.error = "达到最大轮数限制";
  }

  result.pending_steering = take_steering();
  result.pending_follow_up = take_follow_up();

  const std::string reason = result.aborted         ? "aborted"
                             : result.error.empty() ? "completed"
                                                    : "error";
  emit(on_event, agent_end_event(reason, result.error));
  return result;
}

} // namespace pi::agent
