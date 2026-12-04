#include "agent/loop.hpp"

#include "base/base64.hpp"
#include "base/image_resize.hpp"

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

// 已知的正常停止原因；其余（error/content_filter/refusal/未知值）按错误处理。
bool is_retryable_failure(const std::exception& error) {
  if (const auto* provider_error = dynamic_cast<const provider::ProviderError*>(&error)) {
    switch (provider_error->kind) {
    case provider::ErrorKind::Aborted:
    case provider::ErrorKind::Auth:
    case provider::ErrorKind::BadRequest:
      return false;
    default:
      break;
    }
  }
  return true;
}

bool is_error_stop_reason(std::string_view reason) {
  return !(reason.empty() || reason == "stop" || reason == "toolUse" || reason == "length" ||
           reason == "aborted");
}

Json text_block(std::string_view text) {
  return Json{{"type", "text"}, {"text", std::string{text}}};
}

// 把 string / array / null content 统一成块数组。
Json normalize_content(const Json& content) {
  if (content.is_null()) {
    return Json::array();
  }
  if (content.is_string()) {
    return Json::array({text_block(content.get<std::string>())});
  }
  if (content.is_array()) {
    return content;
  }
  return Json::array();
}

// pi 的 bashExecution → user 文本格式。
std::string bash_execution_text(const Json& message) {
  std::string text = "Ran `" + message.value("command", "") + "`\n";
  const std::string output = message.value("output", "");
  if (output.empty()) {
    text += "(no output)";
  } else {
    text += "```\n" + output + "\n```";
  }
  if (message.value("cancelled", false)) {
    if (text.find("Command aborted") == std::string::npos) {
      text += "\n\n(command cancelled)";
    }
  } else if (const auto exit = message.find("exitCode");
             exit != message.end() && exit->is_number_integer() && exit->get<int>() != 0) {
    const std::string note = "Command exited with code " + std::to_string(exit->get<int>());
    if (text.find(note) == std::string::npos) {
      text += "\n\n" + note;
    }
  }
  if (message.value("truncated", false)) {
    const bool already_noted =
        text.find("Full output:") != std::string::npos ||
        text.find("Full output could not be saved:") != std::string::npos;
    if (!already_noted) {
      if (const auto full = message.find("fullOutputPath");
          full != message.end() && full->is_string()) {
        text += "\n\n[Output truncated. Full output: " + full->get<std::string>() + "]";
      } else if (const auto error = message.find("fullOutputError");
                 error != message.end() && error->is_string()) {
        text += "\n\n[Output truncated. Full output could not be saved: " +
                error->get<std::string>() + "]";
      }
    }
  }
  return text;
}

// 按模型 inputLimits.images.resize 缩放请求里的图片块。
// 只修改本次请求的副本，会话里保留原图。
void resize_request_images(std::vector<Json>& messages, const base::ImageResizeLimits& limits) {
  if (!limits.active() || !base::image_resize_supported()) {
    return;
  }
  for (auto& message : messages) {
    if (!message.is_object()) {
      continue;
    }
    const auto content = message.find("content");
    if (content == message.end() || !content->is_array()) {
      continue;
    }
    for (auto& block : *content) {
      if (!block.is_object() || block.value("type", "") != "image") {
        continue;
      }
      const std::string mime = block.value("mimeType", "image/png");
      const std::string data = block.value("data", "");
      if (data.empty()) {
        continue;
      }
      const auto bytes = base::base64_decode(data);
      if (!bytes) {
        continue;
      }
      const auto resized = base::resize_image(*bytes, mime, limits);
      if (!resized) {
        continue;
      }
      block["mimeType"] = resized->mime;
      block["data"] = resized->base64;
    }
  }
}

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
      cache_warmer_(provider), tool_runtime_(tools_, options_, abort_) {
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
    CacheWarmingObserver observer;
    {
      std::lock_guard lock(cache_observer_mutex_);
      observer = cache_warming_observer_;
    }
    if (observer) {
      observer(outcome);
    }
  });
}

void AgentLoop::set_cache_warming_observer(CacheWarmingObserver observer) {
  std::lock_guard lock(cache_observer_mutex_);
  cache_warming_observer_ = std::move(observer);
}

void AgentLoop::steer(std::string text) { queue_.steer(std::move(text)); }

void AgentLoop::follow_up(std::string text) { queue_.follow_up(std::move(text)); }

void AgentLoop::abort() {
  abort_.store(true, std::memory_order_relaxed);
}

void AgentLoop::abort_retry() {
  abort_retry_.store(true, std::memory_order_relaxed);
}

void AgentLoop::clear_abort() {
  abort_.store(false, std::memory_order_relaxed);
}

QueuedMessages AgentLoop::clear_queue() { return queue_.clear(); }

std::size_t AgentLoop::queued_count() const { return queue_.size(); }

std::vector<std::string> AgentLoop::take_steering() { return queue_.take_steering(); }

std::vector<std::string> AgentLoop::take_follow_up() { return queue_.take_follow_up(); }

void AgentLoop::set_steering_mode(QueueMode mode) { queue_.set_steering_mode(mode); }

void AgentLoop::set_follow_up_mode(QueueMode mode) { queue_.set_follow_up_mode(mode); }

QueueMode AgentLoop::steering_mode() const { return queue_.steering_mode(); }

QueueMode AgentLoop::follow_up_mode() const { return queue_.follow_up_mode(); }

bool AgentLoop::has_steering() { return queue_.has_steering(); }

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
  cache_provider_.clear();
  cache_model_.clear();
}

void AgentLoop::arm_cache_warmer(bool idle) {
  // idle 模式只在 run 结束后预热；streaming 模式只在工具执行期间预热。
  if (idle == options_.cache_warming.streaming) {
    return;
  }
  if (!cache_request_ || options_.cache_retention == provider::CacheRetention::None ||
      options_.cache_ttl_ms <= 0 || !options_.cache_warming.enabled) {
    return;
  }
  // fallback provider 应答时不预热：下次真实请求会先走主 provider，
  // 用 fallback 的前缀预热主 provider 无意义。
  if (!cache_request_->provider.empty() && !cache_provider_.empty() &&
      cache_request_->provider != cache_provider_) {
    return;
  }
  if (!cache_request_->model.empty() && !cache_model_.empty() &&
      cache_request_->model != cache_model_) {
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
  compacting_.store(true, std::memory_order_relaxed);
  struct CompactingReset {
    std::atomic_bool& flag;
    ~CompactingReset() { flag.store(false, std::memory_order_relaxed); }
  } reset{compacting_};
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

  context::CompactionSettings settings = options_.compaction;
  settings.provider = options_.provider;
  settings.model = options_.model;
  settings.session_id = std::string{session_.header().id};
  settings.context_hook = options_.context_hook;
  settings.before_headers = options_.before_provider_headers;
  settings.before_request = options_.before_provider_request;

  const context::CompactionResult result = context::compact_session(
      session_, provider_, settings, custom_instructions, estimate.tokens, &abort_);

  // estimated_tokens_after 只含摘要 + 保留消息；补上 system/tools 才是完整上下文。
  const std::int64_t prefix_tokens =
      result.compacted ? context::estimate_context_tokens({}, request.system, request.tools).tokens
                       : 0;

  outcome.compacted = result.compacted;
  outcome.aborted = result.aborted;
  outcome.error = result.error;
  outcome.summary = result.summary;
  outcome.first_kept_entry_id = result.first_kept_entry_id;
  outcome.tokens_before = result.tokens_before;
  outcome.tokens_after = result.estimated_tokens_after + prefix_tokens;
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
    event.tokens_after = result.estimated_tokens_after + prefix_tokens;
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
  request.provider = options_.provider;
  request.model = options_.model;
  request.session_id = std::string{session_.header().id};
  request.system = options_.system;
  request.thinking = options_.thinking;
  request.reasoning_model = options_.model_reasoning;
  request.effort = options_.effort;
  request.thinking_level = options_.thinking_level;
  request.max_tokens = options_.max_tokens;

  const std::vector<const session::Entry*> path = session_.context_path();

  // 先收集 context_edit：同一 target 以路径上最后一条为准。
  std::unordered_map<std::string, const session::Entry*> edits;
  for (const auto* entry : path) {
    if (!entry->is("context_edit")) {
      continue;
    }
    const auto target = entry->raw().find("targetId");
    if (target != entry->raw().end() && target->is_string()) {
      edits[target->get<std::string>()] = entry;
    }
  }

  for (const auto* entry : path) {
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
    if (entry->is("custom_message")) {
      // 扩展注入的消息参与模型上下文，投影为 user。
      const auto& raw = entry->raw();
      Json message = Json::object();
      message["role"] = "user";
      message["content"] = normalize_content(raw.value("content", Json::array()));
      message["timestamp"] = raw.value("timestamp", Json{});
      request.messages.push_back(std::move(message));
      continue;
    }
    if (!entry->is_message()) {
      continue;
    }
    const std::string_view role = entry->message().role();
    // system prompt 通过 request.system 发送；会话里的 system 消息用于回放/迁移。
    if (role == "system") {
      continue;
    }

    Json message = entry->message().raw();

    // 扩展的 append-only 上下文改写：null 表示从模型上下文移除。
    if (const auto edit_it = edits.find(std::string{entry->id()}); edit_it != edits.end()) {
      const auto replacement = edit_it->second->raw().find("replacement");
      if (replacement == edit_it->second->raw().end() || replacement->is_null()) {
        continue;
      }
      if (replacement->is_object()) {
        const auto content = replacement->find("content");
        if (content != replacement->end()) {
          message["content"] = normalize_content(*content);
        }
      }
    }

    if (role == "bashExecution") {
      if (message.value("excludeFromContext", false)) {
        continue;
      }
      Json projected = Json::object();
      projected["role"] = "user";
      projected["content"] = Json::array({text_block(bash_execution_text(message))});
      projected["timestamp"] = message.value("timestamp", Json{});
      request.messages.push_back(std::move(projected));
      continue;
    }
    if (role == "custom") {
      Json projected = Json::object();
      projected["role"] = "user";
      projected["content"] = normalize_content(message.value("content", Json::array()));
      projected["timestamp"] = message.value("timestamp", Json{});
      request.messages.push_back(std::move(projected));
      continue;
    }
    if (role == "branchSummary" || role == "compactionSummary") {
      const std::string summary = message.value("summary", "");
      if (summary.empty()) {
        continue;
      }
      const bool branch = role == "branchSummary";
      Json projected = Json::object();
      projected["role"] = "user";
      projected["content"] = Json::array({text_block(
          (branch ? std::string{kBranchSummaryPrefix} : std::string{kCompactionPrefix}) + summary +
          (branch ? std::string{kBranchSummarySuffix} : std::string{kCompactionSuffix}))});
      projected["timestamp"] = message.value("timestamp", Json{});
      request.messages.push_back(std::move(projected));
      continue;
    }

    if (message.contains("content") && message["content"].is_null()) {
      message["content"] = Json::array();
    }
    request.messages.push_back(std::move(message));
  }
  request.tools = tools_.specs();
  request.cache_retention = options_.cache_retention;
  return request;
}

void AgentLoop::append_user_message(const std::string& text, const AgentEventCallback& on_event,
                                    const std::vector<Json>& images) {
  Json message = make_user_message(text, images);
  session_.append_message(message);

  // pi 的 JSON/RPC 事件流对用户消息也发送 message_start/message_end。
  AgentEvent start;
  start.kind = AgentEvent::Kind::MessageStart;
  start.message = message;
  emit(on_event, start);

  AgentEvent event;
  event.kind = AgentEvent::Kind::MessageEnd;
  event.message = message;
  emit(on_event, event);
}

Json AgentLoop::append_tool_result(const provider::ToolCall& call, const ToolResult& result,
                                   const AgentEventCallback& on_event) {
  Json message = make_tool_message(call, result);
  session_.append_message(message);

  AgentEvent event;
  event.kind = AgentEvent::Kind::ToolEnd;
  event.tool_call_id = call.id;
  event.tool_name = call.name;
  event.tool_message = message;
  emit(on_event, event);

  // pi 在 tool_execution_end 之后补 toolResult 的 message_start/message_end。
  AgentEvent message_start;
  message_start.kind = AgentEvent::Kind::MessageStart;
  message_start.message = message;
  emit(on_event, message_start);

  AgentEvent message_end;
  message_end.kind = AgentEvent::Kind::MessageEnd;
  message_end.message = message;
  emit(on_event, message_end);
  return message;
}

void AgentLoop::emit_system_message(const AgentEventCallback& on_event) {
  const auto branch = session_.active_branch();
  for (auto it = branch.rbegin(); it != branch.rend(); ++it) {
    const auto* entry = *it;
    if (!entry->is_message() || entry->message().role() != "system") {
      continue;
    }
    AgentEvent start;
    start.kind = AgentEvent::Kind::MessageStart;
    start.message = entry->message().raw();
    emit(on_event, start);
    AgentEvent end = start;
    end.kind = AgentEvent::Kind::MessageEnd;
    emit(on_event, end);
    return;
  }
}

void AgentLoop::emit_agent_end(const AgentEventCallback& on_event, const std::string& reason,
                               const std::string& error) {
  AgentEvent event = agent_end_event(reason, error);
  for (const auto* entry : session_.active_branch()) {
    if (entry->is_message()) {
      event.messages.push_back(entry->message().raw());
    }
  }
  emit(on_event, event);
}

AgentEventCallback AgentLoop::observe(const AgentEventCallback& on_event) const {
  if (!options_.on_event) {
    return on_event;
  }
  const auto observer = options_.on_event;
  return [observer, on_event](const AgentEvent& event) {
    observer(event);
    if (on_event) {
      on_event(event);
    }
  };
}

RunResult AgentLoop::run(std::string user_text, AgentEventCallback on_event,
                         const std::vector<Json>& images) {
  const AgentEventCallback forward = observe(on_event);
  {
    AgentEvent event;
    event.kind = AgentEvent::Kind::AgentStart;
    emit(forward, event);
  }
  emit_system_message(forward);
  if (!images.empty() && !options_.supports_images) {
    RunResult result;
    result.error = "当前模型不支持图片输入";
    emit_agent_end(forward, "error", result.error);
    return result;
  }
  cancel_cache_warming();
  abort_retry_.store(false, std::memory_order_relaxed);
  if (options_.input) {
    auto rewritten = options_.input(user_text);
    if (!rewritten) {
      RunResult result;
      result.error = "插件拒绝了本次输入";
      emit_agent_end(forward, "error", result.error);
      return result;
    }
    user_text = std::move(*rewritten);
  }
  if (options_.before_agent_start) {
    auto rewritten = options_.before_agent_start(user_text);
    if (!rewritten) {
      RunResult result;
      result.error = "插件拒绝了本次输入";
      emit_agent_end(forward, "error", result.error);
      return result;
    }
    user_text = std::move(*rewritten);
  }
  append_user_message(user_text, forward, images);
  running_.store(true, std::memory_order_relaxed);
  RunResult result = run_loop(forward);
  running_.store(false, std::memory_order_relaxed);
  if (!result.aborted) {
    arm_cache_warmer();
  }
  return result;
}

RunResult AgentLoop::continue_run(AgentEventCallback on_event) {
  const AgentEventCallback forward = observe(on_event);
  {
    AgentEvent event;
    event.kind = AgentEvent::Kind::AgentStart;
    emit(forward, event);
  }
  emit_system_message(forward);
  cancel_cache_warming();
  abort_retry_.store(false, std::memory_order_relaxed);
  running_.store(true, std::memory_order_relaxed);
  RunResult result = run_loop(forward);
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
    emit_agent_end(on_event, "aborted", "");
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

    provider::ChatRequest request = build_request();
    if (options_.context_hook) {
      options_.context_hook(request.messages);
    }
    if (options_.supports_images && options_.image_resize.active()) {
      resize_request_images(request.messages, options_.image_resize);
    }
    if (options_.before_provider_headers) {
      options_.before_provider_headers(request.extra_headers);
    }
    if (options_.before_provider_request) {
      options_.before_provider_request(request);
    }
    cached_context_tokens_.store(
        context::estimate_context_tokens(request.messages, request.system, request.tools).tokens,
        std::memory_order_relaxed);
    const provider::ProviderStreamInfo stream_info{
        request.provider, request.model, std::string{provider::api_name(provider_.api())}};
    const auto stream_observer = options_.on_provider_stream_event;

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
      bool text_opened = false;
      bool thinking_opened = false;
      std::vector<std::string> open_tool_ids;
      const auto emit_delta = [&on_event, turn](std::string_view channel, std::string_view phase,
                                                std::string text, std::string tool_id = {},
                                                std::string tool_name = {}) {
        AgentEvent event;
        event.kind = AgentEvent::Kind::MessageDelta;
        event.turn = turn;
        event.channel = channel;
        event.phase = phase;
        event.text = std::move(text);
        event.tool_call_id = std::move(tool_id);
        event.tool_name = std::move(tool_name);
        emit(on_event, event);
      };
      cache_warmer_.cancel();
      try {
        reply = provider_.chat(
            request,
            [&](const provider::StreamEvent& stream_event) {
              if (stream_observer) {
                stream_observer(stream_info, stream_event);
              }
              switch (stream_event.kind) {
              case provider::StreamEvent::Kind::TextDelta:
                streamed = true;
                if (!text_opened) {
                  text_opened = true;
                  emit_delta("text", "start", "");
                }
                emit_delta("text", "delta", stream_event.text);
                break;
              case provider::StreamEvent::Kind::ThinkingDelta:
                streamed = true;
                if (!thinking_opened) {
                  thinking_opened = true;
                  emit_delta("thinking", "start", "");
                }
                emit_delta("thinking", "delta", stream_event.text);
                break;
              case provider::StreamEvent::Kind::ToolCallDelta: {
                streamed = true;
                const bool first = std::find(open_tool_ids.begin(), open_tool_ids.end(),
                                             stream_event.tool_id) == open_tool_ids.end();
                if (first) {
                  open_tool_ids.push_back(stream_event.tool_id);
                  emit_delta("tool", "start", "", stream_event.tool_id, stream_event.tool_name);
                }
                emit_delta("tool", "delta", stream_event.arguments_delta, stream_event.tool_id,
                           stream_event.tool_name);
                break;
              }
              case provider::StreamEvent::Kind::Stop:
              case provider::StreamEvent::Kind::Error:
                return;
              }
            },
            &abort_);
        // 非流式 provider：补齐 start/delta/end，保证事件形状一致。
        if (!text_opened && !reply.text.empty()) {
          text_opened = true;
          emit_delta("text", "start", "");
          emit_delta("text", "delta", reply.text);
        }
        if (!thinking_opened && !reply.thinking.empty()) {
          thinking_opened = true;
          emit_delta("thinking", "start", "");
          emit_delta("thinking", "delta", reply.thinking);
        }
        for (const auto& call : reply.tool_calls) {
          const bool first =
              std::find(open_tool_ids.begin(), open_tool_ids.end(), call.id) == open_tool_ids.end();
          if (first) {
            emit_delta("tool", "start", "", call.id, call.name);
            emit_delta("tool", "delta", call.arguments, call.id, call.name);
          }
          AgentEvent end;
          end.kind = AgentEvent::Kind::MessageDelta;
          end.turn = turn;
          end.channel = "tool";
          end.phase = "end";
          end.tool_call_id = call.id;
          end.tool_name = call.name;
          try {
            end.tool_arguments = Json::parse(call.arguments);
          } catch (const std::exception&) {
            end.tool_arguments = Json::object();
          }
          emit(on_event, end);
        }
        if (text_opened) {
          emit_delta("text", "end", reply.text);
        }
        if (thinking_opened) {
          emit_delta("thinking", "end", reply.thinking);
        }
        break;
      } catch (const std::exception& e) {
        if (abort_.load(std::memory_order_relaxed)) {
          // 中止时把已经流出来的内容落盘，避免“界面上显示了一半，会话里
          // 什么都没有”。只有收到过内容才写，纯空中止保持原行为。
          if (const auto* provider_error = dynamic_cast<const provider::ProviderError*>(&e);
              provider_error != nullptr && provider_error->partial.has_value()) {
            provider::ChatResult partial = *provider_error->partial;
            if (!partial.text.empty() || !partial.thinking.empty() ||
                !partial.tool_calls.empty()) {
              partial.stop_reason = "aborted";
              Json message = partial.to_session_message(session::epoch_millis_now());
              session_.append_message(message);
              AgentEvent message_end;
              message_end.kind = AgentEvent::Kind::MessageEnd;
              message_end.turn = turn;
              message_end.message = message;
              emit(on_event, message_end);
              AgentEvent turn_end;
              turn_end.kind = AgentEvent::Kind::TurnEnd;
              turn_end.turn = turn;
              turn_end.message = message;
              emit(on_event, turn_end);
            }
          }
          result.aborted = true;
          result.pending_steering = take_steering();
          result.pending_follow_up = take_follow_up();
          emit_agent_end(on_event, "aborted", "");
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
        // ProviderError 说明 provider 层已按 max_retries 重试过；这部分计入总预算，
        // 避免两层叠加成 4×4 次请求。普通 std::runtime_error（流解析等）仍由
        // agent 层兜底重试。
        const auto* provider_failure = dynamic_cast<const provider::ProviderError*>(&e);
        const bool provider_already_retried =
            provider_failure != nullptr && provider_failure->after_retries;
        const int provider_retries_consumed =
            provider_already_retried ? std::max(0, options_.provider_retry_max) : 0;
        const int retry_budget =
            std::max(0, options_.auto_retry_max - provider_retries_consumed);
        if (!streamed && options_.auto_retry && is_retryable_failure(e) &&
            retry_attempt < retry_budget &&
            !abort_retry_.load(std::memory_order_relaxed)) {
          ++retry_attempt;
          std::int64_t delay = options_.auto_retry_base_ms;
          for (int i = 1; i < retry_attempt; ++i) {
            delay = std::min(delay * 2, options_.auto_retry_max_delay_ms);
          }
          // 服务端明确要求等待时，不早于 Retry-After 重试。
          if (const auto* provider_error = dynamic_cast<const provider::ProviderError*>(&e);
              provider_error != nullptr && provider_error->retry_after_ms.has_value()) {
            delay = std::max(delay, std::min(*provider_error->retry_after_ms,
                                             options_.auto_retry_max_delay_ms));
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
            emit_agent_end(on_event, "aborted", "");
            return result;
          }
          result.error = std::string{e.what()} + "（自动重试已取消）";
          result.pending_steering = take_steering();
          result.pending_follow_up = take_follow_up();
          emit_agent_end(on_event, "error", result.error);
          return result;
        }
        result.error = e.what();
        result.pending_steering = take_steering();
        result.pending_follow_up = take_follow_up();
        emit_agent_end(on_event, "error", result.error);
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
      AgentEvent event;
      event.kind = AgentEvent::Kind::TurnEnd;
      event.turn = turn;
      event.message = assistant_message;
      emit(on_event, event);
      result.aborted = true;
      break;
    }

    // provider 明确报告错误（或未知停止原因）：不执行工具、不当作成功。
    if (is_error_stop_reason(reply.stop_reason)) {
      AgentEvent event;
      event.kind = AgentEvent::Kind::TurnEnd;
      event.turn = turn;
      event.message = assistant_message;
      emit(on_event, event);
      result.error = "provider 返回错误停止原因: " + reply.stop_reason;
      emit_agent_end(on_event, "error", result.error);
      return result;
    }

    // 输出被截断且带工具调用：参数可能不完整，一律不执行，补错误结果让模型重发。
    if (reply.stop_reason == "length" && !reply.tool_calls.empty()) {
      Json failed_results = Json::array();
      for (const auto& call : reply.tool_calls) {
        AgentEvent start;
        start.kind = AgentEvent::Kind::ToolStart;
        start.turn = turn;
        start.tool_call_id = call.id;
        start.tool_name = call.name;
        start.tool_arguments = call.parsed_arguments();
        emit(on_event, start);
        const ToolResult failed{
            "Tool call \"" + call.name +
                "\" was not executed: the response hit the output token limit, so its "
                "arguments may be truncated. Re-issue the tool call with complete arguments.",
            true};
        failed_results.push_back(append_tool_result(call, failed, on_event));
      }
      AgentEvent event;
      event.kind = AgentEvent::Kind::TurnEnd;
      event.turn = turn;
      event.message = assistant_message;
      event.tool_results = std::move(failed_results);
      emit(on_event, event);
      continue;
    }

    // 没有工具调用：本轮结束。steering 优先开下一轮，其次 follow-up。
    if (reply.tool_calls.empty()) {
      {
        AgentEvent event;
        event.kind = AgentEvent::Kind::TurnEnd;
        event.turn = turn;
        event.message = assistant_message;
        emit(on_event, event);
      }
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

    // streaming 模式：在可能较长的工具执行期间预热上一次请求的前缀。
    arm_cache_warmer(false);
    Json tool_results = Json::array();
    tool_runtime_.execute_batch(
        reply.tool_calls, context, turn, on_event,
        [this, &on_event, &tool_results](const provider::ToolCall& call,
                                         const ToolResult& tool_result) {
          tool_results.push_back(append_tool_result(call, tool_result, on_event));
        });

    if (abort_.load(std::memory_order_relaxed)) {
      AgentEvent event;
      event.kind = AgentEvent::Kind::TurnEnd;
      event.turn = turn;
      event.message = assistant_message;
      event.tool_results = std::move(tool_results);
      emit(on_event, event);
      result.aborted = true;
      break;
    }

    {
      AgentEvent event;
      event.kind = AgentEvent::Kind::TurnEnd;
      event.turn = turn;
      event.message = assistant_message;
      event.tool_results = std::move(tool_results);
      emit(on_event, event);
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
  emit_agent_end(on_event, reason, result.error);
  return result;
}

} // namespace pi::agent
