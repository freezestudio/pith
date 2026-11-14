#pragma once

// grep：按行搜索文件内容，输出 `路径:行号: 文本`（上下文行用 '-'）。
// 遵循 .gitignore；默认 100 条匹配 / 50 KiB 上限，单行截断到 500 字符。

#include "agent/tool.hpp"

namespace pi::tool {

class GrepTool final : public agent::Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "grep"; }
  [[nodiscard]] std::string_view description() const noexcept override;
  [[nodiscard]] agent::Json parameters() const override;
  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override;
};

} // namespace pi::tool
