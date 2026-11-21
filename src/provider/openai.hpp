#pragma once

// OpenAI Chat Completions 兼容实现，针对 DeepSeek 验证。
//
// 请求：POST {base_url}/chat/completions
// 流式：data-only SSE，结束标记 data: [DONE]
// 思考：delta.reasoning_content；工具：delta.tool_calls 增量分片

#include "provider/types.hpp"
#include "base/sse.hpp"

#include <string>
#include <string_view>

namespace pi::provider {

// 把 pi 会话 message 转成 OpenAI 消息对象。
[[nodiscard]] Json to_openai_message(const Json& pi_message,
                                    bool requires_reasoning_content = false);

[[nodiscard]] Json build_openai_body(const Config& config, const ChatRequest& request);

// 独立的流式解码器：只吃字节，不碰网络，便于离线单测。
class OpenAiStreamParser {
public:
  explicit OpenAiStreamParser(EventCallback on_event = {});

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
  bool done_ = false;
};

} // namespace pi::provider
