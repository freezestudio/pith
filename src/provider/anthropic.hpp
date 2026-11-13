#pragma once

// Anthropic Messages 兼容实现，针对 DeepSeek 的 /anthropic 端点验证。
//
// 请求：POST {base_url}/anthropic/v1/messages
// 流式：命名事件 message_start / content_block_* / message_delta / message_stop
// 思考：thinking_delta + signature_delta；工具：tool_use + input_json_delta

#include "provider/types.hpp"
#include "util/sse.hpp"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pi::provider {

[[nodiscard]] Json to_anthropic_message(const Json& pi_message);
[[nodiscard]] Json build_anthropic_messages(const std::vector<Json>& pi_messages);
[[nodiscard]] Json build_anthropic_body(const Config& config, const ChatRequest& request);

class AnthropicStreamParser {
public:
  explicit AnthropicStreamParser(EventCallback on_event = {});

  void feed(std::string_view bytes);
  void finish();

  [[nodiscard]] const ChatResult& result() const noexcept { return result_; }

private:
  void handle_sse(pi::sse::Event&& event);
  void parse_usage(const Json& usage);
  void emit(const StreamEvent& event);

  pi::sse::Parser sse_;
  ChatResult result_;
  EventCallback on_event_;
  // content_block index → 类型，用于校验 delta 落在正确的块上。
  std::vector<std::string> block_types_;
  // tool_use 的 content_block index → result_.tool_calls 下标。
  std::unordered_map<int, std::size_t> tool_by_block_;
  bool done_ = false;
};

} // namespace pi::provider
