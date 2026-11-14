#include "tui/line_editor.hpp"

#include "util/utf8.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace pi::tui {

namespace {

bool is_space(char c) {
  return c == ' ' || c == '\t';
}

// 向前跳过空白与单词，返回新的字节索引。
std::size_t skip_word_backward(std::string_view text, std::size_t index) {
  while (index > 0) {
    const std::size_t prev = pi::utf8::prev_codepoint(text, index);
    if (!is_space(text[prev])) {
      break;
    }
    index = prev;
  }
  while (index > 0) {
    const std::size_t prev = pi::utf8::prev_codepoint(text, index);
    if (is_space(text[prev])) {
      break;
    }
    index = prev;
  }
  return index;
}

} // namespace

void LineEditor::insert(std::string_view text) {
  buffer_.insert(cursor_, text);
  cursor_ += text.size();
  history_index_ = std::string::npos;
}

void LineEditor::backspace() {
  if (cursor_ == 0) {
    return;
  }
  const std::size_t prev = pi::utf8::prev_codepoint(buffer_, cursor_);
  buffer_.erase(prev, cursor_ - prev);
  cursor_ = prev;
  history_index_ = std::string::npos;
}

void LineEditor::delete_forward() {
  if (cursor_ >= buffer_.size()) {
    return;
  }
  const std::size_t next = pi::utf8::next_codepoint(buffer_, cursor_);
  buffer_.erase(cursor_, next - cursor_);
  history_index_ = std::string::npos;
}

void LineEditor::move_left() {
  cursor_ = pi::utf8::prev_codepoint(buffer_, cursor_);
}

void LineEditor::move_right() {
  cursor_ = pi::utf8::next_codepoint(buffer_, cursor_);
}

void LineEditor::move_word_left() {
  cursor_ = skip_word_backward(buffer_, cursor_);
}

void LineEditor::move_word_right() {
  while (cursor_ < buffer_.size()) {
    const std::size_t next = pi::utf8::next_codepoint(buffer_, cursor_);
    if (!is_space(buffer_[cursor_])) {
      break;
    }
    cursor_ = next;
  }
  while (cursor_ < buffer_.size()) {
    const std::size_t next = pi::utf8::next_codepoint(buffer_, cursor_);
    if (is_space(buffer_[cursor_])) {
      break;
    }
    cursor_ = next;
  }
}

void LineEditor::move_home() {
  cursor_ = 0;
}

void LineEditor::move_end() {
  cursor_ = buffer_.size();
}

void LineEditor::delete_to_end() {
  buffer_.erase(cursor_);
  history_index_ = std::string::npos;
}

void LineEditor::delete_to_start() {
  buffer_.erase(0, cursor_);
  cursor_ = 0;
  history_index_ = std::string::npos;
}

void LineEditor::delete_word_backward() {
  const std::size_t start = skip_word_backward(buffer_, cursor_);
  buffer_.erase(start, cursor_ - start);
  cursor_ = start;
  history_index_ = std::string::npos;
}

void LineEditor::reset_history_cursor() {
  history_index_ = std::string::npos;
  draft_.clear();
}

bool LineEditor::history_prev() {
  if (history_.empty()) {
    return false;
  }
  if (history_index_ == std::string::npos) {
    draft_ = buffer_;
    history_index_ = history_.size() - 1;
  } else if (history_index_ > 0) {
    --history_index_;
  } else {
    return false;
  }
  buffer_ = history_[history_index_];
  cursor_ = buffer_.size();
  return true;
}

bool LineEditor::history_next() {
  if (history_index_ == std::string::npos) {
    return false;
  }
  if (history_index_ + 1 < history_.size()) {
    ++history_index_;
    buffer_ = history_[history_index_];
  } else {
    buffer_ = draft_;
    reset_history_cursor();
  }
  cursor_ = buffer_.size();
  return true;
}

std::string LineEditor::take() {
  std::string text = std::move(buffer_);
  buffer_.clear();
  cursor_ = 0;
  reset_history_cursor();

  if (!text.empty() && (history_.empty() || history_.back() != text)) {
    history_.push_back(text);
    if (history_.size() > kMaxHistory) {
      history_.erase(history_.begin());
    }
  }
  return text;
}

void LineEditor::clear() {
  buffer_.clear();
  cursor_ = 0;
  reset_history_cursor();
}

void LineEditor::set_text(std::string text, std::size_t cursor) {
  buffer_ = std::move(text);
  cursor_ = std::min(cursor, buffer_.size());
  reset_history_cursor();
}

} // namespace pi::tui
