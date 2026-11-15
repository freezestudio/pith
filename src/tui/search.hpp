#pragma once

// transcript 搜索：ANSI 感知的行内匹配、可见列坐标与高亮。

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

struct SearchMatch {
  std::size_t line = 0;
  // 可见列（0-based，按终端显示宽度）。
  std::size_t start_col = 0;
  std::size_t end_col = 0;
  // 用于结果列表的单行预览（已去 ANSI、裁剪）。
  std::string preview;
};

[[nodiscard]] std::string strip_ansi(std::string_view text);

// 大小写不敏感（ASCII）的子串搜索；每个匹配都会返回。
[[nodiscard]] std::vector<SearchMatch> search_transcript(const std::vector<std::string>& lines,
                                                         std::string_view query,
                                                         std::size_t max_matches = 200);

// 在含 ANSI 的行中按可见列插入 open/close 控制序列。
[[nodiscard]] std::string highlight_ansi_span(std::string_view line, std::size_t start_col,
                                              std::size_t end_col, std::string_view open,
                                              std::string_view close);

} // namespace pi::tui
