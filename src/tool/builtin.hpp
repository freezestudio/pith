#pragma once

// 内置工具注册。agent 只需调用一次。

#include "tool_api/tool.hpp"

namespace pi::tool {

void register_builtin_tools(agent::ToolRegistry& registry);

} // namespace pi::tool
