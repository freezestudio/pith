#pragma once

// write：覆盖写入文件，自动创建父目录。

#include "tool_api/tool.hpp"

namespace pi::tool {

class WriteTool final : public agent::Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "write"; }
  [[nodiscard]] std::string_view description() const noexcept override;
  [[nodiscard]] agent::Json parameters() const override;
  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override;
};

} // namespace pi::tool
