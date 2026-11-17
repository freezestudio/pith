#pragma once

// find：按 glob 匹配文件与目录，输出相对搜索根的路径（POSIX 分隔符）。
// 遵循 .gitignore；默认 1000 条 / 50 KiB 上限。

#include "tool_api/tool.hpp"

namespace pi::tool {

class FindTool final : public agent::Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "find"; }
  [[nodiscard]] std::string_view description() const noexcept override;
  [[nodiscard]] agent::Json parameters() const override;
  [[nodiscard]] agent::ToolExecutionMode execution_mode() const noexcept override {
    return agent::ToolExecutionMode::Parallel;
  }
  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override;
};

} // namespace pi::tool
