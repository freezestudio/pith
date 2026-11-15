#pragma once

// 行级 unified diff（Myers）。用于 edit 工具生成 details.diff 与 TUI 预览。
// 只依赖标准库；对超大改动会限制搜索深度，避免病态输入拖垮进程。

#include <string>
#include <string_view>

namespace pi::tool {

struct DiffResult {
  std::string unified;
  // 新文件中第一个改动行的 1-based 行号；没有改动时为 0。
  std::size_t first_changed_line = 0;
  bool complete = true;
};

[[nodiscard]] DiffResult unified_diff(std::string_view old_text, std::string_view new_text,
                                      std::string_view path, std::size_t context_lines = 4);

} // namespace pi::tool
