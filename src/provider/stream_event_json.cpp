#include "provider/stream_event_json.hpp"

namespace pi::provider {

namespace {

std::string_view kind_name(StreamEvent::Kind kind) {
  switch (kind) {
    case StreamEvent::Kind::TextDelta:
      return "textDelta";
    case StreamEvent::Kind::ThinkingDelta:
      return "thinkingDelta";
    case StreamEvent::Kind::ToolCallDelta:
      return "toolCallDelta";
    case StreamEvent::Kind::Stop:
      return "stop";
    case StreamEvent::Kind::Error:
      return "error";
  }
  return "unknown";
}

} // namespace

Json stream_event_to_json(const ProviderStreamInfo& info, const StreamEvent& event) {
  Json data{{"kind", std::string{kind_name(event.kind)}}};
  switch (event.kind) {
    case StreamEvent::Kind::TextDelta:
    case StreamEvent::Kind::ThinkingDelta:
    case StreamEvent::Kind::Error:
      data["text"] = event.text;
      break;
    case StreamEvent::Kind::ToolCallDelta:
      data["toolIndex"] = event.tool_index;
      data["toolId"] = event.tool_id;
      data["toolName"] = event.tool_name;
      data["argumentsDelta"] = event.arguments_delta;
      break;
    case StreamEvent::Kind::Stop:
      data["stopReason"] = event.stop_reason;
      data["usage"] = usage_to_json(event.usage);
      break;
  }
  return Json{{"provider", info.provider},
              {"model", info.model},
              {"api", info.api},
              {"data", std::move(data)}};
}

} // namespace pi::provider
