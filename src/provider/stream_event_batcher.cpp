#include "provider/stream_event_batcher.hpp"

#include <utility>

namespace pi::provider {

StreamEventBatcher::StreamEventBatcher(Flush flush, std::int64_t window_ms,
                                       std::size_t max_chars)
    : flush_(std::move(flush)), window_ms_(window_ms < 0 ? 0 : window_ms),
      max_chars_(max_chars == 0 ? 1 : max_chars) {}

bool StreamEventBatcher::window_elapsed() const {
  if (pending_ == Pending::None) {
    return false;
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - last_flush_)
                           .count();
  return elapsed >= window_ms_;
}

void StreamEventBatcher::flush_locked() {
  if (pending_ == Pending::None) {
    return;
  }
  StreamEvent event;
  switch (pending_) {
    case Pending::Text:
      event.kind = StreamEvent::Kind::TextDelta;
      event.text = std::move(text_);
      break;
    case Pending::Thinking:
      event.kind = StreamEvent::Kind::ThinkingDelta;
      event.text = std::move(text_);
      break;
    case Pending::Tool:
      event.kind = StreamEvent::Kind::ToolCallDelta;
      event.tool_index = tool_index_;
      event.tool_id = tool_id_;
      event.tool_name = tool_name_;
      event.arguments_delta = std::move(text_);
      break;
    case Pending::None:
      return;
  }
  text_.clear();
  pending_ = Pending::None;
  last_flush_ = std::chrono::steady_clock::now();
  if (flush_) {
    flush_(info_, event);
  }
}

void StreamEventBatcher::flush() { flush_locked(); }

void StreamEventBatcher::push(const ProviderStreamInfo& info, const StreamEvent& event) {
  switch (event.kind) {
    case StreamEvent::Kind::TextDelta:
    case StreamEvent::Kind::ThinkingDelta: {
      const Pending kind =
          event.kind == StreamEvent::Kind::TextDelta ? Pending::Text : Pending::Thinking;
      const bool same = pending_ == kind && info_.provider == info.provider &&
                        info_.model == info.model && info_.api == info.api;
      if (!same || window_elapsed()) {
        flush_locked();
        info_ = info;
        pending_ = kind;
        last_flush_ = std::chrono::steady_clock::now();
      }
      text_ += event.text;
      if (text_.size() >= max_chars_) {
        flush_locked();
      }
      return;
    }
    case StreamEvent::Kind::ToolCallDelta: {
      const bool same = pending_ == Pending::Tool && info_.provider == info.provider &&
                        info_.model == info.model && info_.api == info.api &&
                        tool_index_ == event.tool_index && tool_id_ == event.tool_id;
      if (!same || window_elapsed()) {
        flush_locked();
        info_ = info;
        pending_ = Pending::Tool;
        tool_index_ = event.tool_index;
        tool_id_ = event.tool_id;
        tool_name_ = event.tool_name;
        last_flush_ = std::chrono::steady_clock::now();
      }
      if (!event.tool_name.empty()) {
        tool_name_ = event.tool_name;
      }
      text_ += event.arguments_delta;
      if (text_.size() >= max_chars_) {
        flush_locked();
      }
      return;
    }
    case StreamEvent::Kind::Stop:
    case StreamEvent::Kind::Error:
      flush_locked();
      if (flush_) {
        flush_(info, event);
      }
      return;
  }
}

} // namespace pi::provider
