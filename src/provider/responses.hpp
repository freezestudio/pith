#pragma once

// OpenAI Responses API（/v1/responses，SSE 事件流）。

#include "provider/types.hpp"
#include "base/sse.hpp"

#include <string_view>
#include <unordered_map>

namespace pi::provider {

[[nodiscard]] Json build_responses_body(const Config& config, const ChatRequest& request);

class ResponsesStreamParser {
public:
  explicit ResponsesStreamParser(EventCallback on_event = {});

  void feed(std::string_view bytes);
  void finish();

  [[nodiscard]] const ChatResult& result() const noexcept { return result_; }
  [[nodiscard]] const std::string& error() const noexcept { return error_; }

private:
  void handle_sse(pi::sse::Event&& event);
  void apply_usage(const Json& response);
  void emit(const StreamEvent& event);
  [[nodiscard]] ToolCall& tool_for_item(const std::string& item_id);

  pi::sse::Parser sse_;
  ChatResult result_;
  EventCallback on_event_;
  std::string error_;
  std::unordered_map<std::string, std::size_t> tool_index_;
  int next_tool_index_ = 0;
  bool finished_ = false;
};

} // namespace pi::provider
