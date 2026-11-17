#pragma once

// bash：在 cwd 下执行 shell 命令，捕获 stdout+stderr。
// 输出超过 64 KiB 时保留首尾并写入完整日志；超时杀进程组。

#include "tool_api/tool.hpp"

namespace pi::tool {

class BashTool final : public agent::Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "bash"; }
  [[nodiscard]] std::string_view description() const noexcept override;
  [[nodiscard]] agent::Json parameters() const override;
  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override;
  agent::ToolResult execute_with_updates(const agent::Json& arguments,
                                         const agent::ToolContext& context,
                                         const agent::ToolUpdateCallback& on_update) override;
};

} // namespace pi::tool
