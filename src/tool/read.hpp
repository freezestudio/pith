#pragma once

// read：读取文本文件，支持 offset/limit（1-based 行号）。
// 行为对齐 pi：输出原始文本、无行号；截断时提示继续读取的位置。

#include "tool_api/tool.hpp"

namespace pi::tool {

class ReadTool final : public agent::Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "read"; }
  [[nodiscard]] std::string_view description() const noexcept override;
  [[nodiscard]] agent::Json parameters() const override;
  [[nodiscard]] agent::ToolExecutionMode execution_mode() const noexcept override {
    return agent::ToolExecutionMode::Parallel;
  }
  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override;
};

} // namespace pi::tool
