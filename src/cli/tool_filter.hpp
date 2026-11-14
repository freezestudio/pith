#pragma once

// 工具白/黑名单：对齐 pi 的 --no-tools / --no-builtin-tools / --tools / --exclude-tools。

#include <string>
#include <string_view>
#include <vector>

namespace pi::cli {

struct ToolFilter {
  bool no_tools = false;
  bool no_builtin_tools = false;
  // 逗号分隔列表已拆分；条目支持 * ? 通配，以及 +name / -name 增删。
  std::vector<std::string> allow;
  std::vector<std::string> exclude;

  [[nodiscard]] bool allowed(std::string_view name) const;
};

[[nodiscard]] bool glob_match(std::string_view pattern, std::string_view text);

// 拆分逗号列表并 trim；忽略空项。
[[nodiscard]] std::vector<std::string> split_tool_list(std::string_view value);

} // namespace pi::cli
