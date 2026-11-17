#pragma once

// Server-Sent Events 增量解析器。
//
// 只做协议分帧，不负责网络。provider 层把 libcurl 收到的字节喂进来，
// 通过回调拿到完整事件。这样 SSE 逻辑可以完全离线单测。

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace pi::sse {

struct Event {
  std::string event{"message"};
  std::string data;
  std::string id;
  std::optional<int> retry_ms;

  // OpenAI/Anthropic 的流结束标记
  [[nodiscard]] bool is_done() const { return data == "[DONE]"; }
};

class Parser {
public:
  using Callback = std::function<void(Event&&)>;

  // 追加字节流；每凑齐一个事件调用一次 on_event。
  void feed(std::string_view bytes, const Callback& on_event);

  // 二进制视图重载（网络缓冲区）。
  void feed(std::span<const std::byte> bytes, const Callback& on_event) {
    feed(std::string_view{reinterpret_cast<const char*>(bytes.data()), bytes.size()}, on_event);
  }

  // 丢弃未完成的行与字段（连接重建时用）。
  void reset();

private:
  void process_line(std::string_view line, const Callback& on_event);
  void dispatch(const Callback& on_event);

  std::string buffer_;
  Event current_;
  bool has_data_ = false;
};

} // namespace pi::sse
