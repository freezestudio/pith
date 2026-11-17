#include "tui/tool_view.hpp"

#include "tui/format.hpp"

#include <algorithm>

namespace pi::tui {

std::vector<std::string> render_tool_block(const LastToolOutput& block, bool expanded,
                                           const ToolLinePainter& paint) {
  if (!expanded) {
    return block.collapsed_lines;
  }
  std::vector<std::string> raw;
  if (block.is_diff) {
    raw = format_diff_preview(block.text, 4000);
  } else {
    raw = format_indented_lines(block.text);
    if (raw.size() > 4000) {
      raw.resize(4000);
      raw.emplace_back(" \u2026");
    }
  }
  std::vector<std::string> out;
  out.reserve(raw.size());
  for (const auto& line : raw) {
    if (block.is_diff) {
      const ToolLineStyle style = line.starts_with("+")    ? ToolLineStyle::Add
                                  : line.starts_with("-")  ? ToolLineStyle::Del
                                  : line.starts_with("@@") ? ToolLineStyle::Hunk
                                                           : ToolLineStyle::Normal;
      out.push_back(paint(" " + line, style));
    } else {
      out.push_back(paint(line, block.is_error ? ToolLineStyle::Error : ToolLineStyle::Normal));
    }
  }
  return out;
}

std::size_t find_tool_block_at(const std::vector<LastToolOutput>& blocks, std::size_t line) {
  for (std::size_t index = 0; index < blocks.size(); ++index) {
    const auto& block = blocks[index];
    if (!block.valid || block.line_count == 0 || line < block.start_line ||
        line >= block.start_line + block.line_count) {
      continue;
    }
    return index;
  }
  return static_cast<std::size_t>(-1);
}

} // namespace pi::tui
