#pragma once

// Google Gemini（generative language）实现。
//
// POST {base}/v1beta/models/{model}:streamGenerateContent?alt=sse
// SSE 每行 data: {"candidates":[...],"usageMetadata":{...}}
// 工具：functionCall/functionResponse，无增量参数。

#include "provider/types.hpp"
#include "base/sse.hpp"

#include <string_view>

namespace pi::provider {

[[nodiscard]] Json build_google_body(const Config& config, const ChatRequest& request);

// 流式请求 URL；baseUrl 可带 /v1beta，函数会归一化。
[[nodiscard]] std::string google_stream_url(std::string_view base_url,
                                            std::string_view model);

class GoogleStreamParser {
public:
  explicit GoogleStreamParser(EventCallback on_event = {});

  void feed(std::string_view bytes);
  void finish();

  [[nodiscard]] const ChatResult& result() const noexcept { return result_; }
  [[nodiscard]] const std::string& error() const noexcept { return error_; }

private:
  void handle_sse(pi::sse::Event&& event);
  void parse_usage(const Json& usage);
  void emit(const StreamEvent& event);

  pi::sse::Parser sse_;
  ChatResult result_;
  EventCallback on_event_;
  std::string error_;
  int tool_calls_ = 0;
  bool finished_ = false;
};

} // namespace pi::provider
