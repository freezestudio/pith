#pragma once

// provider_stream_event 的批量聚合：按时间/字符数合并文本与工具增量，
// 降低大响应下逐 token 通知插件的开销。
//
// - text/thinking：同类增量合并，超过窗口或字符上限时 flush。
// - toolCallDelta：同一 toolIndex/toolId 的参数增量合并。
// - stop/error：先 flush 再立即透传。

#include "provider/types.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace pi::provider {

class StreamEventBatcher {
public:
  using Flush = std::function<void(const ProviderStreamInfo&, const StreamEvent&)>;

  explicit StreamEventBatcher(Flush flush, std::int64_t window_ms = 100,
                              std::size_t max_chars = 1024);

  void push(const ProviderStreamInfo& info, const StreamEvent& event);
  void flush();

private:
  enum class Pending { None, Text, Thinking, Tool };

  void flush_locked();
  bool window_elapsed() const;

  Flush flush_;
  std::int64_t window_ms_ = 100;
  std::size_t max_chars_ = 1024;

  Pending pending_ = Pending::None;
  ProviderStreamInfo info_;
  std::string text_;
  int tool_index_ = 0;
  std::string tool_id_;
  std::string tool_name_;
  std::chrono::steady_clock::time_point last_flush_{};
};

} // namespace pi::provider
