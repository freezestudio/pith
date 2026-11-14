#pragma once

// 单行编辑器：UTF-8 安全的插入/删除/移动与历史。
// 纯逻辑、不碰终端，便于单测。

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

class LineEditor {
public:
  void insert(std::string_view text);
  void backspace();
  void delete_forward();
  void move_left();
  void move_right();
  void move_word_left();
  void move_word_right();
  void move_home();
  void move_end();
  void delete_to_end();
  void delete_to_start();
  void delete_word_backward();

  // 返回是否移动（到达边界返回 false）。
  bool history_prev();
  bool history_next();

  // 提交：记录历史、清空缓冲并返回文本。
  std::string take();
  void clear();
  // 补全等场景：整体替换文本并设置光标（按字节索引）。
  void set_text(std::string text, std::size_t cursor);

  [[nodiscard]] const std::string& text() const noexcept { return buffer_; }
  [[nodiscard]] std::size_t cursor() const noexcept { return cursor_; }
  [[nodiscard]] bool empty() const noexcept { return buffer_.empty(); }

private:
  static constexpr std::size_t kMaxHistory = 200;

  void reset_history_cursor();

  std::string buffer_;
  std::size_t cursor_ = 0;
  std::vector<std::string> history_;
  // npos 表示正在编辑新行。
  std::size_t history_index_ = std::string::npos;
  std::string draft_;
};

} // namespace pi::tui
