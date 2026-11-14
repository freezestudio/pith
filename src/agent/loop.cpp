#include "agent/loop.hpp"

#include <filesystem>
#include <stdexcept>
#include <utility>

namespace pi::agent {

namespace {

Json make_user_message(const std::string& text) {
  Json block = Json::object();
  block["type"] = "text";
  block["text"] = text;

  Json message = Json::object();
  message["role"] = "user";
  message["content"] = Json::array({std::move(block)});
  message["timestamp"] = session::epoch_millis_now();
  return message;
}

Json make_tool_message(const provider::ToolCall& call, const ToolResult& result) {
  Json block = Json::object();
  block["type"] = "text";
  block["text"] = result.text;

  Json message = Json::object();
  message["role"] = "toolResult";
  message["toolCallId"] = call.id;
  message["toolName"] = call.name;
  message["content"] = Json::array({std::move(block)});
  message["isError"] = result.is_error;
  if (!result.details.empty()) {
    message["details"] = result.details;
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
    : provider_(provider), session_(session), tools_(tools), options_(std::move(options)) {}

void AgentLoop::steer(std::string text) {
  std::lock_guard lock(mutex_);
  steering_.push_back(std::move(text));
}

void AgentLoop::follow_up(std::string text) {
  std::lock_guard lock(mutex_);
  follow_up_.push_back(std::move(text));
}

void AgentLoop::abort() {
  abort_.store(true, std::memory_order_relaxed);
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
  out.swap(steering_);
  return out;
}

std::vector<std::string> AgentLoop::take_follow_up() {
  std::lock_guard lock(mutex_);
  std::vector<std::string> out;
  out.swap(follow_up_);
  return out;
}

bool AgentLoop::has_steering() {
  std::lock_guard lock(mutex_);
  return !steering_.empty();
}

provider::ChatRequest AgentLoop::build_request() const {
  provider::ChatRequest request;
  request.system = options_.system;
  request.thinking = options_.thinking;
  request.effort = options_.effort;
  request.max_tokens = options_.max_tokens;

  for (const auto* entry : session_.active_branch()) {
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
  return request;
}

void AgentLoop::append_user_message(const std::string& text, const AgentEventCallback& on_event) {
  Json message = make_user_message(text);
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

ToolResult AgentLoop::execute_tool(const provider::ToolCall& call, const ToolContext& context) {
  const Json arguments = call.parsed_arguments();
  if (arguments.contains("__raw")) {
    return ToolResult{"工具参数不是合法 JSON: " + call.arguments, true, Json::object()};
  }

  Tool* tool = tools_.find(call.name);
  if (tool == nullptr) {
    return ToolResult{"未知工具: " + call.name, true, Json::object()};
  }

  try {
    return tool->execute(arguments, context);
  } catch (const std::exception& e) {
    return ToolResult{std::string{"工具执行异常: "} + e.what(), true, Json::object()};
  }
}

RunResult AgentLoop::run(std::string user_text, AgentEventCallback on_event) {
  {
    AgentEvent event;
    event.kind = AgentEvent::Kind::AgentStart;
    emit(on_event, event);
  }
  append_user_message(user_text, on_event);
  return run_loop(on_event);
}

RunResult AgentLoop::continue_run(AgentEventCallback on_event) {
  {
    AgentEvent event;
    event.kind = AgentEvent::Kind::AgentStart;
    emit(on_event, event);
  }
  return run_loop(on_event);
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

  for (int turn = 0; turn < options_.max_turns; ++turn) {
    result.turns = turn + 1;

    if (abort_.load(std::memory_order_relaxed)) {
      result.aborted = true;
      break;
    }

    // 请求前先落盘所有排队中的 steering。
    for (const auto& text : take_steering()) {
      append_user_message(text, on_event);
    }

    {
      AgentEvent event;
      event.kind = AgentEvent::Kind::TurnStart;
      event.turn = turn;
      emit(on_event, event);
    }

    const provider::ChatRequest request = build_request();

    {
      AgentEvent event;
      event.kind = AgentEvent::Kind::MessageStart;
      event.turn = turn;
      event.message = Json{{"role", "assistant"}, {"content", Json::array()}};
      emit(on_event, event);
    }

    provider::ChatResult reply;
    try {
      reply = provider_.chat(
          request,
          [&on_event, turn](const provider::StreamEvent& stream_event) {
            AgentEvent event;
            event.kind = AgentEvent::Kind::MessageDelta;
            event.turn = turn;
            switch (stream_event.kind) {
            case provider::StreamEvent::Kind::TextDelta:
              event.channel = "text";
              event.text = stream_event.text;
              break;
            case provider::StreamEvent::Kind::ThinkingDelta:
              event.channel = "thinking";
              event.text = stream_event.text;
              break;
            case provider::StreamEvent::Kind::ToolCallDelta:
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
    } catch (const std::exception& e) {
      result.error = e.what();
      result.pending_steering = take_steering();
      result.pending_follow_up = take_follow_up();
      emit(on_event, agent_end_event("error", result.error));
      return result;
    }

    Json assistant_message = reply.to_session_message(session::epoch_millis_now());
    session_.append_message(assistant_message);

    {
      AgentEvent event;
      event.kind = AgentEvent::Kind::MessageEnd;
      event.turn = turn;
      event.message = assistant_message;
      emit(on_event, event);
    }

    if (abort_.load(std::memory_order_relaxed) || reply.stop_reason == "aborted") {
      result.aborted = true;
      break;
    }

    // 没有工具调用：本轮结束。只有 follow-up 能再开一轮。
    if (reply.tool_calls.empty()) {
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

    bool interrupted = false;
    for (std::size_t i = 0; i < reply.tool_calls.size(); ++i) {
      if (abort_.load(std::memory_order_relaxed) || has_steering()) {
        interrupted = true;
        const std::string reason =
            abort_.load(std::memory_order_relaxed) ? "已中止" : "被 steering 中断";
        for (std::size_t j = i; j < reply.tool_calls.size(); ++j) {
          append_tool_result(reply.tool_calls[j], ToolResult{reason, true, Json::object()},
                             on_event);
        }
        break;
      }

      const auto& call = reply.tool_calls[i];

      {
        AgentEvent event;
        event.kind = AgentEvent::Kind::ToolStart;
        event.turn = turn;
        event.tool_call_id = call.id;
        event.tool_name = call.name;
        event.tool_arguments = call.parsed_arguments();
        emit(on_event, event);
      }

      const ToolResult tool_result = execute_tool(call, context);
      append_tool_result(call, tool_result, on_event);
    }

    if (abort_.load(std::memory_order_relaxed)) {
      result.aborted = true;
      break;
    }

    // steering 在工具执行期间到达：追加后进入下一轮。
    for (const auto& text : take_steering()) {
      append_user_message(text, on_event);
    }

    (void)interrupted;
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
