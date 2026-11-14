#pragma once

// ls：列出目录内容（含点文件），目录带 '/' 后缀，按名称忽略大小写排序。
// 默认 500 条 / 50 KiB 上限。

#include "agent/tool.hpp"

namespace pi::tool {

class LsTool final : public agent::Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "ls"; }
  [[nodiscard]] std::string_view description() const noexcept override;
  [[nodiscard]] agent::Json parameters() const override;
  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override;
};

} // namespace pi::tool
