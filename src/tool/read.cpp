#include "tool/read.hpp"

#include "tool/fs.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace pi::tool {

namespace {

constexpr int kDefaultLimit = 2000;

} // namespace

std::string_view ReadTool::description() const noexcept {
  return "Read a text file. Returns raw content without line numbers. "
         "Use offset/limit (1-based line numbers) for large files.";
}

agent::Json ReadTool::parameters() const {
  return agent::Json::parse(R"json({
    "type": "object",
    "properties": {
      "path": {"type": "string", "description": "File path (absolute, ~/..., or relative to cwd)"},
      "offset": {"type": "integer", "description": "1-based first line to read (default 1)"},
      "limit": {"type": "integer", "description": "Maximum number of lines to read (default 2000)"}
    },
    "required": ["path"]
  })json");
}

agent::ToolResult ReadTool::execute(const agent::Json& arguments,
                                    const agent::ToolContext& context) {
  const std::string raw_path = arguments.value("path", "");
  if (raw_path.empty()) {
    return agent::ToolResult{"缺少 path 参数", true, agent::Json::object()};
  }

  const auto path = resolve_path(raw_path, context.cwd);
  std::string error;
  const std::string data = read_text_file(path, error);
  if (!error.empty()) {
    return agent::ToolResult{error, true, agent::Json::object()};
  }
  if (data.find('\0') != std::string::npos) {
    return agent::ToolResult{"文件包含二进制内容，无法以文本读取: " + path.native(), true,
                             agent::Json::object()};
  }

  // 行索引：保存每行起点与长度（不含换行符）。
  std::vector<std::pair<std::size_t, std::size_t>> lines;
  std::size_t start = 0;
  for (std::size_t i = 0; i < data.size(); ++i) {
    if (data[i] == '\n') {
      lines.emplace_back(start, i - start);
      start = i + 1;
    }
  }
  if (start < data.size()) {
    lines.emplace_back(start, data.size() - start);
  }

  int offset = arguments.value("offset", 1);
  int limit = arguments.value("limit", kDefaultLimit);
  if (offset < 1) {
    offset = 1;
  }
  if (limit <= 0) {
    limit = kDefaultLimit;
  }

  const std::size_t total = lines.size();
  if (total == 0) {
    return agent::ToolResult{"", false, agent::Json::object()};
  }
  if (static_cast<std::size_t>(offset) > total) {
    return agent::ToolResult{"offset 超出文件行数（共 " + std::to_string(total) + " 行）", true,
                             agent::Json::object()};
  }

  const std::size_t begin = static_cast<std::size_t>(offset) - 1;
  const std::size_t end = std::min(total, begin + static_cast<std::size_t>(limit));

  std::string out;
  for (std::size_t i = begin; i < end; ++i) {
    out.append(data, lines[i].first, lines[i].second);
    out.push_back('\n');
  }
  if (end < total) {
    out += "\n[" + std::to_string(total - end) +
           " more lines in file. Use offset=" + std::to_string(end + 1) + " to continue.]";
  }

  return agent::ToolResult{std::move(out), false, agent::Json::object()};
}

} // namespace pi::tool
