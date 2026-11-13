#include "tool/edit.hpp"

#include "tool/fs.hpp"

#include <fstream>
#include <string>

namespace pi::tool {

std::string_view EditTool::description() const noexcept {
  return "Replace exact text blocks in a file. Each oldText must match exactly once, "
         "including whitespace and newlines. Multiple edits are applied in order.";
}

agent::Json EditTool::parameters() const {
  return agent::Json::parse(R"json({
    "type": "object",
    "properties": {
      "path": {"type": "string", "description": "File path (absolute, ~/..., or relative to cwd)"},
      "edits": {
        "type": "array",
        "description": "Text replacements applied in order",
        "items": {
          "type": "object",
          "properties": {
            "oldText": {"type": "string", "description": "Exact text to find (must be unique)"},
            "newText": {"type": "string", "description": "Replacement text"}
          },
          "required": ["oldText", "newText"]
        }
      }
    },
    "required": ["path", "edits"]
  })json");
}

agent::ToolResult EditTool::execute(const agent::Json& arguments,
                                    const agent::ToolContext& context) {
  const std::string raw_path = arguments.value("path", "");
  if (raw_path.empty()) {
    return agent::ToolResult{"缺少 path 参数", true, agent::Json::object()};
  }

  const auto edits_it = arguments.find("edits");
  if (edits_it == arguments.end() || !edits_it->is_array() || edits_it->empty()) {
    return agent::ToolResult{"edits 必须是非空数组", true, agent::Json::object()};
  }

  const auto path = resolve_path(raw_path, context.cwd);
  std::string error;
  std::string text = read_text_file(path, error);
  if (!error.empty()) {
    return agent::ToolResult{error, true, agent::Json::object()};
  }
  if (text.find('\0') != std::string::npos) {
    return agent::ToolResult{"文件包含二进制内容，无法编辑: " + path.native(), true,
                             agent::Json::object()};
  }

  std::size_t replaced = 0;
  for (const auto& edit : *edits_it) {
    if (!edit.is_object()) {
      return agent::ToolResult{"edits 的元素必须是对象", true, agent::Json::object()};
    }
    const std::string old_text = edit.value("oldText", "");
    const std::string new_text = edit.value("newText", "");
    if (old_text.empty()) {
      return agent::ToolResult{"oldText 不能为空", true, agent::Json::object()};
    }

    const std::size_t first = text.find(old_text);
    if (first == std::string::npos) {
      return agent::ToolResult{"Could not find the exact text in " + path.native() +
                                   ". The old text must match exactly including all whitespace "
                                   "and newlines.",
                               true, agent::Json::object()};
    }
    if (text.find(old_text, first + old_text.size()) != std::string::npos) {
      return agent::ToolResult{"Found multiple occurrences of the text in " + path.native() +
                                   ". The text must be unique to replace safely.",
                               true, agent::Json::object()};
    }

    text.replace(first, old_text.size(), new_text);
    ++replaced;
  }

  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return agent::ToolResult{"无法写入文件: " + path.native(), true, agent::Json::object()};
  }
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  out.flush();
  if (!out) {
    return agent::ToolResult{"写入文件失败: " + path.native(), true, agent::Json::object()};
  }

  return agent::ToolResult{"Successfully replaced " + std::to_string(replaced) + " block(s) in " +
                               path.native(),
                           false, agent::Json::object()};
}

} // namespace pi::tool
