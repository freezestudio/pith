#include "tool/write.hpp"

#include "tool/fs.hpp"
#include "tool_api/sandbox.hpp"

#include <fstream>
#include <system_error>

namespace pi::tool {

std::string_view WriteTool::description() const noexcept {
  return "Write content to a file, creating parent directories as needed. "
         "Overwrites existing files.";
}

agent::Json WriteTool::parameters() const {
  return agent::Json::parse(R"json({
    "type": "object",
    "properties": {
      "path": {"type": "string", "description": "File path (absolute, ~/..., or relative to cwd)"},
      "content": {"type": "string", "description": "Full file content to write"}
    },
    "required": ["path", "content"]
  })json");
}

agent::ToolResult WriteTool::execute(const agent::Json& arguments,
                                     const agent::ToolContext& context) {
  const std::string raw_path = arguments.value("path", "");
  if (raw_path.empty()) {
    return agent::ToolResult{"缺少 path 参数", true, agent::Json::object()};
  }
  if (!arguments.contains("content") || !arguments["content"].is_string()) {
    return agent::ToolResult{"缺少 content 参数", true, agent::Json::object()};
  }
  const std::string content = arguments["content"].get<std::string>();

  const auto path = resolve_path(raw_path, context.cwd);
  if (const auto denied = check_write_path(path, context.sandbox)) {
    return agent::ToolResult{*denied, true, agent::Json::object()};
  }

  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return agent::ToolResult{"无法创建目录 " + path.parent_path().native() + ": " + ec.message(),
                               true, agent::Json::object()};
    }
  }

  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return agent::ToolResult{"无法写入文件: " + path.native(), true, agent::Json::object()};
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.flush();
  if (!out) {
    return agent::ToolResult{"写入文件失败: " + path.native(), true, agent::Json::object()};
  }

  return agent::ToolResult{"Successfully wrote to " + path.native(), false, agent::Json::object()};
}

} // namespace pi::tool
