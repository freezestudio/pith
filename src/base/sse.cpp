#include "base/sse.hpp"

#include <charconv>

namespace pi::sse {

void Parser::feed(std::string_view bytes, const Callback& on_event) {
  buffer_.append(bytes);

  std::size_t pos = 0;
  while (true) {
    const auto nl = buffer_.find('\n', pos);
    if (nl == std::string::npos) {
      break;
    }
    std::string_view line(buffer_.data() + pos, nl - pos);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    pos = nl + 1;
    process_line(line, on_event);
  }

  // 保留未完成的一行，等待下一次 feed
  if (pos > 0) {
    buffer_.erase(0, pos);
  }
}

void Parser::reset() {
  buffer_.clear();
  current_ = Event{};
  has_data_ = false;
}

void Parser::process_line(std::string_view line, const Callback& on_event) {
  if (line.empty()) {
    dispatch(on_event);
    return;
  }
  // 以 ':' 开头的是注释
  if (line.front() == ':') {
    return;
  }

  const auto colon = line.find(':');
  const std::string_view field = colon == std::string_view::npos ? line : line.substr(0, colon);
  std::string_view value =
      colon == std::string_view::npos ? std::string_view{} : line.substr(colon + 1);

  // 规范：冒号后只去掉一个前导空格
  if (!value.empty() && value.front() == ' ') {
    value.remove_prefix(1);
  }

  if (field == "data") {
    if (has_data_) {
      current_.data.push_back('\n');
    }
    current_.data.append(value);
    has_data_ = true;
  } else if (field == "event") {
    current_.event.assign(value);
  } else if (field == "id") {
    current_.id.assign(value);
  } else if (field == "retry") {
    int ms = 0;
    const auto* first = value.data();
    const auto* last = first + value.size();
    if (auto [ptr, ec] = std::from_chars(first, last, ms);
        ec == std::errc{} && ptr == last && ms >= 0) {
      current_.retry_ms = ms;
    }
  }
  // 其他字段按规范忽略
}

void Parser::dispatch(const Callback& on_event) {
  // 空行但没有 data：不产生事件（keep-alive / 纯注释块）
  if (!has_data_) {
    current_ = Event{};
    return;
  }

  Event ev = std::move(current_);
  current_ = Event{};
  has_data_ = false;

  if (on_event) {
    on_event(std::move(ev));
  }
}

} // namespace pi::sse
