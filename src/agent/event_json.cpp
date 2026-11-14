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

} // namespace pi::agent
