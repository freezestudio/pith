#include "tui/line_editor.hpp"

#include "util/utf8.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace pi::tui {

namespace {

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n';
}

// 光标所在行的起始字节（行首；行首本身属于该行）。
std::size_t line_start_of(std::string_view text, std::size_t index) {
  if (index == 0) {
    return 0;
  }
  const std::size_t pos = text.rfind('\n', index - 1);
  return pos == std::string_view::npos ? 0 : pos + 1;
}

// 光标所在行的结束字节（'\n' 的位置或文本末尾）。
std::size_t line_end_of(std::string_view text, std::size_t index) {
  const std::size_t pos = text.find('\n', index);
  return pos == std::string_view::npos ? text.size() : pos;
}

// [from, to) 的终端显示宽度。
std::size_t column_width(std::string_view text, std::size_t from, std::size_t to) {
  return pi::utf8::display_width(text.substr(from, to - from));
}

// 在 [start, end) 内按目标显示列找最近的字节位置（不越过行尾）。
std::size_t cursor_for_column(std::string_view text, std::size_t start, std::size_t end,
                              std::size_t target) {
  std::size_t offset = start;
  std::size_t width = 0;
  while (offset < end) {
    const auto decoded = pi::utf8::decode(text, offset);
    const std::size_t cell =
        static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    if (width + cell > target) {
      break;
    }
    width += cell;
    offset += decoded.length;
  }
  return offset;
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

void LineEditor::begin_typing_edit() {
  if (typing_run_) {
    return;
  }
  yank_active_ = false;
  undo_.push_back(Snapshot{buffer_, cursor_});
  if (undo_.size() > 100) {
    undo_.erase(undo_.begin());
  }
  typing_run_ = true;
}

void LineEditor::begin_discrete_edit() {
  yank_active_ = false;
  undo_.push_back(Snapshot{buffer_, cursor_});
  if (undo_.size() > 100) {
    undo_.erase(undo_.begin());
  }
  typing_run_ = false;
}

bool LineEditor::undo() {
  if (undo_.empty()) {
    return false;
  }
  Snapshot snapshot = std::move(undo_.back());
  undo_.pop_back();
  buffer_ = std::move(snapshot.text);
  cursor_ = std::min(snapshot.cursor, buffer_.size());
  typing_run_ = false;
  reset_preferred_column();
  history_index_ = std::string::npos;
  return true;
}

void LineEditor::yank() {
  if (kill_ring_.empty()) {
    return;
  }
  typing_run_ = false;
  const std::size_t start = cursor_;
  insert(kill_ring_);
  yank_start_ = start;
  yank_end_ = cursor_;
  yank_active_ = true;
  kill_pos_ = kill_history_.empty() ? 0 : kill_history_.size() - 1;
}

void LineEditor::yank_pop() {
  if (!yank_active_ || kill_history_.size() < 2 || yank_end_ > buffer_.size()) {
    return;
  }
  const std::size_t length = yank_end_ - yank_start_;
  if (buffer_.compare(yank_start_, length, kill_history_[kill_pos_]) != 0) {
    yank_active_ = false;
    return;
  }
  kill_pos_ = (kill_pos_ + kill_history_.size() - 1) % kill_history_.size();
  const std::string& text = kill_history_[kill_pos_];
  buffer_.replace(yank_start_, length, text);
  yank_end_ = yank_start_ + text.size();
  cursor_ = yank_end_;
  reset_preferred_column();
  history_index_ = std::string::npos;
}

void LineEditor::remember_kill(std::string text) {
  if (text.empty()) {
    return;
  }
  kill_ring_ = text;
  if (kill_history_.empty() || kill_history_.back() != text) {
    kill_history_.push_back(std::move(text));
    if (kill_history_.size() > 20) {
      kill_history_.erase(kill_history_.begin());
    }
  }
  kill_pos_ = kill_history_.size() - 1;
  yank_active_ = false;
}

void LineEditor::insert(std::string_view text) {
  if (text.empty()) {
    return;
  }
  begin_typing_edit();
  buffer_.insert(cursor_, text);
  cursor_ += text.size();
  reset_preferred_column();
  history_index_ = std::string::npos;
}

std::string LineEditor::marker_for(unsigned id, std::string_view text) const {
  std::size_t lines = 1;
  for (char c : text) {
    if (c == '\n') {
      ++lines;
    }
  }
  std::string marker = "[paste #" + std::to_string(id);
  if (lines > 1) {
    marker += " +" + std::to_string(lines) + " lines";
  } else {
    marker += " " + std::to_string(text.size()) + " chars";
  }
  marker += "]";
  return marker;
}

void LineEditor::insert_paste(std::string_view text) {
  std::size_t lines = 1;
  for (char c : text) {
    if (c == '\n') {
      ++lines;
    }
  }
  // 小粘贴直接插入；大粘贴保留占位符，避免多行输入区被撑爆。
  if (lines <= 10 && text.size() <= 2000) {
    insert(text);
    return;
  }
  const unsigned id = ++paste_counter_;
  pastes_[id] = std::string{text};
  typing_run_ = false;
  insert(marker_for(id, text));
  // 占位符作为独立编辑步骤，后续输入不应并入同一次 undo。
  typing_run_ = false;
}

std::string LineEditor::expanded_text() const {
  if (pastes_.empty()) {
    return buffer_;
  }
  std::string out = buffer_;
  for (const auto& [id, text] : pastes_) {
    const std::string marker = marker_for(id, text);
    std::size_t pos = 0;
    while ((pos = out.find(marker, pos)) != std::string::npos) {
      out.replace(pos, marker.size(), text);
      pos += text.size();
    }
  }
  return out;
}

void LineEditor::clear_pastes() {
  pastes_.clear();
  paste_counter_ = 0;
}

void LineEditor::backspace() {
  if (cursor_ == 0) {
    return;
  }
  begin_typing_edit();
  const std::size_t prev = pi::utf8::prev_codepoint(buffer_, cursor_);
  buffer_.erase(prev, cursor_ - prev);
  cursor_ = prev;
  reset_preferred_column();
  history_index_ = std::string::npos;
}

void LineEditor::delete_forward() {
  if (cursor_ >= buffer_.size()) {
    return;
  }
  begin_typing_edit();
  const std::size_t next = pi::utf8::next_codepoint(buffer_, cursor_);
  buffer_.erase(cursor_, next - cursor_);
  reset_preferred_column();
  history_index_ = std::string::npos;
}

void LineEditor::move_left() {
  cursor_ = pi::utf8::prev_codepoint(buffer_, cursor_);
  typing_run_ = false;
  reset_preferred_column();
}

void LineEditor::move_right() {
  cursor_ = pi::utf8::next_codepoint(buffer_, cursor_);
  typing_run_ = false;
  reset_preferred_column();
}

void LineEditor::move_word_left() {
  cursor_ = skip_word_backward(buffer_, cursor_);
  typing_run_ = false;
  reset_preferred_column();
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
  typing_run_ = false;
  reset_preferred_column();
}

void LineEditor::move_home() {
  cursor_ = line_start_of(buffer_, cursor_);
  typing_run_ = false;
  reset_preferred_column();
}

void LineEditor::move_end() {
  cursor_ = line_end_of(buffer_, cursor_);
  typing_run_ = false;
  reset_preferred_column();
}

bool LineEditor::move_up() {
  const std::size_t start = line_start_of(buffer_, cursor_);
  if (start == 0) {
    return false;
  }
  const std::size_t prev_end = start - 1;
  const std::size_t prev_start = line_start_of(buffer_, prev_end);
  const std::size_t target = preferred_column_ != std::string::npos
                                 ? preferred_column_
                                 : column_width(buffer_, start, cursor_);
  cursor_ = cursor_for_column(buffer_, prev_start, prev_end, target);
  preferred_column_ = target;
  typing_run_ = false;
  return true;
}

bool LineEditor::move_down() {
  const std::size_t end = line_end_of(buffer_, cursor_);
  if (end >= buffer_.size()) {
    return false;
  }
  const std::size_t next_start = end + 1;
  const std::size_t next_end = line_end_of(buffer_, next_start);
  const std::size_t target = preferred_column_ != std::string::npos
                                 ? preferred_column_
                                 : column_width(buffer_, line_start_of(buffer_, cursor_), cursor_);
  cursor_ = cursor_for_column(buffer_, next_start, next_end, target);
  preferred_column_ = target;
  typing_run_ = false;
  return true;
}

bool LineEditor::at_first_line() const {
  return line_start_of(buffer_, cursor_) == 0;
}

bool LineEditor::at_last_line() const {
  return line_end_of(buffer_, cursor_) == buffer_.size();
}

void LineEditor::delete_to_end() {
  const std::size_t end = line_end_of(buffer_, cursor_);
  if (end == cursor_) {
    return;
  }
  begin_discrete_edit();
  remember_kill(buffer_.substr(cursor_, end - cursor_));
  buffer_.erase(cursor_, end - cursor_);
  reset_preferred_column();
  history_index_ = std::string::npos;
}

void LineEditor::delete_to_start() {
  const std::size_t start = line_start_of(buffer_, cursor_);
  if (start == cursor_) {
    return;
  }
  begin_discrete_edit();
  remember_kill(buffer_.substr(start, cursor_ - start));
  buffer_.erase(start, cursor_ - start);
  cursor_ = start;
  reset_preferred_column();
  history_index_ = std::string::npos;
}

void LineEditor::delete_word_backward() {
  const std::size_t start = skip_word_backward(buffer_, cursor_);
  if (start == cursor_) {
    return;
  }
  begin_discrete_edit();
  remember_kill(buffer_.substr(start, cursor_ - start));
  buffer_.erase(start, cursor_ - start);
  cursor_ = start;
  reset_preferred_column();
  history_index_ = std::string::npos;
}

void LineEditor::delete_word_forward() {
  std::size_t end = cursor_;
  while (end < buffer_.size() && is_space(buffer_[end])) {
    end = pi::utf8::next_codepoint(buffer_, end);
  }
  while (end < buffer_.size() && !is_space(buffer_[end])) {
    end = pi::utf8::next_codepoint(buffer_, end);
  }
  if (end == cursor_) {
    return;
  }
  begin_discrete_edit();
  remember_kill(buffer_.substr(cursor_, end - cursor_));
  buffer_.erase(cursor_, end - cursor_);
  reset_preferred_column();
  history_index_ = std::string::npos;
}

void LineEditor::reset_preferred_column() {
  preferred_column_ = std::string::npos;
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
  reset_preferred_column();
  undo_.clear();
  typing_run_ = false;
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
  reset_preferred_column();
  undo_.clear();
  typing_run_ = false;
  return true;
}

std::string LineEditor::take() {
  std::string text = expanded_text();
  buffer_.clear();
  cursor_ = 0;
  reset_preferred_column();
  reset_history_cursor();
  clear_pastes();
  undo_.clear();
  typing_run_ = false;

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
  reset_preferred_column();
  reset_history_cursor();
  clear_pastes();
  undo_.clear();
  typing_run_ = false;
}

void LineEditor::set_text(std::string text, std::size_t cursor) {
  buffer_ = std::move(text);
  cursor_ = std::min(cursor, buffer_.size());
  reset_preferred_column();
  reset_history_cursor();
  clear_pastes();
  undo_.clear();
  typing_run_ = false;
}

} // namespace pi::tui
