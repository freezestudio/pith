#pragma once

// TUI 视图状态：搜索、全屏图片、工具块、选区与脚注命中。
//
// 只描述数据；渲染逻辑仍在 App/frontend，便于后续抽出 TranscriptModel。

#include "tui/search.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace pi::tui {

struct SearchState {
  bool active = false;
  std::string query;
  std::vector<SearchMatch> matches;
  std::size_t selected = 0;
};

struct FullscreenImage {
  std::size_t start_line = 0;
  std::size_t height = 10;
  int id = 0;
  std::string base64;
  bool transmitted = false;
};

struct LastToolOutput {
  bool valid = false;
  bool expanded = false;
  bool is_error = false;
  bool is_diff = false;
  std::string text;
  std::size_t start_line = 0;
  std::size_t line_count = 0;
  std::vector<std::string> collapsed_lines;
};

struct Selection {
  bool active = false;
  bool dragging = false;
  std::size_t start_line = 0;
  std::size_t start_col = 0;
  std::size_t end_line = 0;
  std::size_t end_col = 0;
};

// 脚注区域某一行的可点击目标（用于鼠标点击选择器）。
struct FooterHit {
  enum class Kind { None, Completion, Model, Session, Tree };
  Kind kind = Kind::None;
  std::size_t index = 0;
};

} // namespace pi::tui
