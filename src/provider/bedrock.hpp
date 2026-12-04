#pragma once

// AWS Bedrock Converse 流式 provider。
//
// POST https://bedrock-runtime.{region}.amazonaws.com/model/{model}/converse-stream
// 鉴权 SigV4；响应为 application/vnd.amazon.eventstream 二进制分帧。

#include "provider/types.hpp"

#include <string>
#include <string_view>
#include <unordered_map>

namespace pi::provider {

[[nodiscard]] Json build_bedrock_body(const Config& config, const ChatRequest& request);

class BedrockEventStreamParser {
public:
  explicit BedrockEventStreamParser(EventCallback on_event = {});

  void feed(std::string_view bytes);
  void finish();

  [[nodiscard]] const ChatResult& result() const noexcept { return result_; }
  [[nodiscard]] const std::string& error() const noexcept { return error_; }

private:
  void parse_frame(std::string_view frame);
  void handle_event(const std::unordered_map<std::string, std::string>& headers,
                    const Json& payload);
  void emit(const StreamEvent& event);

  std::string buffer_;
  ChatResult result_;
  EventCallback on_event_;
  std::string error_;
  std::unordered_map<int, std::size_t> block_tool_index_;
  int next_tool_index_ = 0;
  bool finished_ = false;
};

[[nodiscard]] std::unique_ptr<Provider> make_bedrock_provider(Config config);

} // namespace pi::provider
