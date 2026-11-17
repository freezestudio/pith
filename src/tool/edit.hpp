#pragma once

// edit：按 oldText/newText 精确替换，支持一次多个块。
// 每块必须在文件中唯一匹配，避免误改。

#include "tool_api/tool.hpp"

namespace pi::tool {

class EditTool final : public agent::Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "edit"; }
  [[nodiscard]] std::string_view description() const noexcept override;
  [[nodiscard]] agent::Json parameters() const override;
  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override;
};

} // namespace pi::tool
