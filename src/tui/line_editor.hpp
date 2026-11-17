#pragma once

// 多行编辑器：UTF-8 安全的插入/删除/移动与历史。
// 纯逻辑、不碰终端，便于单测。文本以 '\n' 分行；Home/End 作用于当前行。

#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pi::tui {

class LineEditor {
public:
  void insert(std::string_view text);
  // 大段粘贴注册为 [paste #N +M lines] 占位符；提交时展开。
  void insert_paste(std::string_view text);
  // 把占位符还原成完整粘贴内容（提交/外部编辑器使用）。
  [[nodiscard]] std::string expanded_text() const;
  void backspace();
  void delete_forward();
  void move_left();
  void move_right();
  void move_word_left();
  void move_word_right();
  void move_home();
  void move_end();
  // 多行：上下移动光标行，保持目标显示列；无法移动返回 false。
  bool move_up();
  bool move_down();
  void delete_to_end();
  void delete_to_start();
  void delete_word_backward();
  void delete_word_forward();
  // 撤销上一次编辑（连续输入/退格合并为一步）。
  bool undo();
  [[nodiscard]] bool can_undo() const noexcept { return !undo_.empty(); }
  // 插入最近一次 kill 的文本（Ctrl-K/U/W 写入）。
  void yank();
  // 用更早的 kill 内容替换最近一次 yank（Alt-Y）。
  void yank_pop();

  [[nodiscard]] bool at_first_line() const;
  [[nodiscard]] bool at_last_line() const;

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
  void reset_preferred_column();
  void clear_pastes();
  void begin_typing_edit();
  void begin_discrete_edit();
  [[nodiscard]] std::string marker_for(unsigned id, std::string_view text) const;

  struct Snapshot {
    std::string text;
    std::size_t cursor = 0;
  };
  std::vector<Snapshot> undo_;
  // 连续输入/退格是否已记录过快照。
  bool typing_run_ = false;
  // Ctrl-K/U/W 最近删除的文本。
  std::string kill_ring_;
  std::vector<std::string> kill_history_;
  std::size_t kill_pos_ = 0;
  bool yank_active_ = false;
  std::size_t yank_start_ = 0;
  std::size_t yank_end_ = 0;
  void remember_kill(std::string text);

  std::string buffer_;
  std::size_t cursor_ = 0;
  // 连续上下移动时保持目标显示列；npos 表示下次重新计算。
  std::size_t preferred_column_ = std::string::npos;
  // 大粘贴占位符：id → 原始文本。
  std::unordered_map<unsigned, std::string> pastes_;
  unsigned paste_counter_ = 0;
  std::vector<std::string> history_;
  // npos 表示正在编辑新行。
  std::size_t history_index_ = std::string::npos;
  std::string draft_;
};

} // namespace pi::tui
