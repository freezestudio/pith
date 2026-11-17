#pragma once

// tool_search：检索并激活未声明给模型的工具（MCP / deferred）。
//
// 只在存在 deferred 工具时出现在请求中；激活结果在下一轮请求生效。

#include "tool_api/tool.hpp"

#include <memory>

namespace pi::tool {

[[nodiscard]] std::shared_ptr<agent::Tool> make_tool_search(agent::ToolRegistry& registry);

} // namespace pi::tool
