#pragma once

// ls：列出目录内容（含点文件），目录带 '/' 后缀，按名称忽略大小写排序。
// 默认 500 条 / 50 KiB 上限。

#include "tool_api/tool.hpp"

namespace pi::tool {

class LsTool final : public agent::Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "ls"; }
  [[nodiscard]] std::string_view description() const noexcept override;
  [[nodiscard]] agent::Json parameters() const override;
  [[nodiscard]] agent::ToolExecutionMode execution_mode() const noexcept override {
    return agent::ToolExecutionMode::Parallel;
  }
  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override;
};

} // namespace pi::tool
