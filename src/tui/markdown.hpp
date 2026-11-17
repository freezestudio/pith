#pragma once

// 轻量 Markdown 渲染：标题、列表、引用、围栏代码、粗体、行内代码、链接、删除线。
// 逐行缓冲；不完整行在 flush() 时输出。纯逻辑，便于单测。

#include "tui/theme.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

class MarkdownRenderer {
public:
  explicit MarkdownRenderer(bool color = true) : color_(color) {}

  void set_color(bool color) noexcept { color_ = color; }
  void set_theme(const Theme& theme) { theme_ = theme; }
  void set_width(std::size_t width) noexcept { max_width_ = width; }

  // 追加文本，返回已经完成的渲染行（含换行）。
  [[nodiscard]] std::string feed(std::string_view text);

  // 输出当前未完成行（含换行）并清空。
  [[nodiscard]] std::string flush();

  void reset();

private:
  [[nodiscard]] std::string render_line(std::string_view line) const;
  [[nodiscard]] std::string render_inline(std::string_view text) const;
  [[nodiscard]] std::string highlight_code(std::string_view line) const;
  [[nodiscard]] std::string render_mermaid(std::string_view line) const;
  [[nodiscard]] std::string
  render_mermaid_block(const std::vector<std::string>& lines) const;
  [[nodiscard]] std::string render_table() const;
  [[nodiscard]] std::string flush_table();
  [[nodiscard]] std::string paint(std::string_view text, std::string_view code) const;
  void process_line(std::string_view line, std::string& out);

  bool color_ = true;
  bool in_code_ = false;
  std::string code_language_;
  bool in_mermaid_ = false;
  std::vector<std::string> mermaid_lines_;
  std::string pending_;
  std::string table_header_;
  std::vector<std::string> table_rows_;
  bool in_table_ = false;
  std::size_t max_width_ = 100;
  Theme theme_;
};

} // namespace pi::tui
