#include "agent/event_json.hpp"

namespace pi::agent {

Json agent_event_to_json(const AgentEvent& event) {
  using Kind = AgentEvent::Kind;
  Json out = Json::object();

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
    Json delta = Json::object();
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
  case Kind::ToolUpdate:
    out["type"] = "tool_execution_update";
    out["toolCallId"] = event.tool_call_id;
    out["toolName"] = event.tool_name;
    out["text"] = event.text;
    out["partialResult"] =
        Json{{"content", Json::array({Json{{"type", "text"}, {"text", event.text}}})}};
    break;
  case Kind::ToolEnd:
    out["type"] = "tool_execution_end";
    out["toolCallId"] = event.tool_call_id;
    out["toolName"] = event.tool_name;
    out["result"] = event.tool_message;
    out["isError"] = event.tool_message.value("isError", false);
    break;
  case Kind::CompactionStart:
    out["type"] = "compaction_start";
    out["reason"] = event.reason;
    break;
  case Kind::CompactionEnd: {
    out["type"] = "compaction_end";
    out["reason"] = event.reason;
    out["aborted"] = event.aborted;
    out["willRetry"] = event.reason == "overflow" && !event.aborted && event.error.empty() &&
                       !event.summary.empty();
    if (!event.error.empty()) {
      out["errorMessage"] = event.error;
      break;
    }
    if (event.summary.empty()) {
      break;
    }
    Json result = Json::object();
    result["summary"] = event.summary;
    result["firstKeptEntryId"] = event.first_kept_entry_id;
    result["tokensBefore"] = event.tokens_before;
    result["estimatedTokensAfter"] = event.tokens_after;
    result["usage"] = event.usage;
    out["result"] = std::move(result);
    break;
  }
  case Kind::AutoRetryStart:
    out["type"] = "auto_retry_start";
    out["attempt"] = event.retry_attempt;
    out["delayMs"] = event.retry_delay_ms;
    if (!event.error.empty()) {
      out["errorMessage"] = event.error;
    }
    break;
  case Kind::AutoRetryEnd:
    out["type"] = "auto_retry_end";
    out["attempt"] = event.retry_attempt;
    out["delayMs"] = event.retry_delay_ms;
    out["aborted"] = event.aborted;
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

} // namespace pi::agent
