#pragma once

// 工具白/黑名单：对齐 pi 的 --no-tools / --no-builtin-tools / --tools / --exclude-tools。

#include <string>
#include <string_view>
#include <vector>

namespace pi::config {

struct ToolFilter {
  bool no_tools = false;
  bool no_builtin_tools = false;
  // 逗号分隔列表已拆分；条目支持 * ? 通配，以及 +name / -name 增删。
  std::vector<std::string> allow;
  std::vector<std::string> exclude;

  [[nodiscard]] bool allowed(std::string_view name) const;
  // 名称是否被 allow 列表显式选中（含 + 前缀）；用于把显式指定的
  // deferred 工具（如 --tools mcp__x）直接激活。
  [[nodiscard]] bool explicitly_allowed(std::string_view name) const;
};

// 拆分逗号列表并 trim；忽略空项。
[[nodiscard]] std::vector<std::string> split_tool_list(std::string_view value);

} // namespace pi::config
