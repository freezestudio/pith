#include "tool/read.hpp"

#include "tool/fs.hpp"
#include "base/image.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pi::tool {

std::string_view ReadTool::description() const noexcept {
  return "Read the contents of a file. Output is truncated to 2000 lines or 50KB "
         "(whichever is hit first). Use offset/limit for large files. When you need "
         "the full file, continue with offset until complete.";
}

agent::Json ReadTool::parameters() const {
  return agent::Json::parse(R"json({
    "type": "object",
    "properties": {
      "path": {"type": "string", "description": "File path (absolute, ~/..., or relative to cwd)"},
      "offset": {"type": "integer", "description": "1-based first line to read (default 1)"},
      "limit": {"type": "integer", "description": "Maximum number of lines to read"}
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

  if (base::detect_image_mime(path).has_value()) {
    std::string image_error;
    const auto image = base::read_image_file(path, image_error);
    if (!image.has_value()) {
      return agent::ToolResult{image_error, true, agent::Json::object()};
    }
    const std::string preview =
        "[image: " + image->mime + ", " + std::to_string(image->bytes) + " bytes]";
    agent::Json image_block = agent::Json::object();
    image_block["type"] = "image";
    image_block["mimeType"] = image->mime;
    image_block["data"] = image->base64;
    agent::Json text_block = agent::Json::object();
    text_block["type"] = "text";
    text_block["text"] = preview;
    agent::ToolResult result;
    result.text = preview;
    result.details = agent::Json{{"mimeType", image->mime}, {"bytes", image->bytes}};
    result.content = {std::move(text_block), std::move(image_block)};
    return result;
  }

  auto data_result = read_text_file(path);
  if (!data_result) {
    return agent::ToolResult{data_result.error().message, true, agent::Json::object()};
  }
  const std::string data = std::move(*data_result);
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
  if (offset < 1) {
    offset = 1;
  }

  bool has_limit = false;
  std::int64_t limit = 0;
  if (const auto it = arguments.find("limit"); it != arguments.end() && it->is_number_integer()) {
    has_limit = true;
    limit = std::max<std::int64_t>(0, it->get<std::int64_t>());
  }

  const std::size_t total = lines.size();
  if (total == 0) {
    return agent::ToolResult{"", false, agent::Json::object()};
  }
  if (static_cast<std::size_t>(offset) > total) {
    return agent::ToolResult{"Offset " + std::to_string(offset) + " is beyond end of file (" +
                                 std::to_string(total) + " lines total)",
                             true, agent::Json::object()};
  }

  const std::size_t begin = static_cast<std::size_t>(offset) - 1;
  const std::size_t end =
      has_limit ? std::min(total, begin + static_cast<std::size_t>(limit)) : total;

  std::string selected;
  for (std::size_t i = begin; i < end; ++i) {
    if (i != begin) {
      selected.push_back('\n');
    }
    selected.append(data, lines[i].first, lines[i].second);
  }

  const TruncatedHead truncation = truncate_head(selected);
  std::string out;
  if (truncation.first_line_exceeds_limit) {
    out = "[Line " + std::to_string(offset) + " is " + format_size(lines[begin].second) +
          ", exceeds " + format_size(kToolOutputMaxBytes) + " limit. Use bash: sed -n '" +
          std::to_string(offset) + "p' " + raw_path + " | head -c " +
          std::to_string(kToolOutputMaxBytes) + "]";
  } else if (truncation.truncated) {
    out = truncation.content;
    const std::size_t end_display = begin + truncation.output_lines;
    const std::size_t next_offset = end_display + 1;
    out += "\n\n[Showing lines " + std::to_string(offset) + "-" + std::to_string(end_display) +
           " of " + std::to_string(total);
    if (truncation.truncated_by == "bytes") {
      out += " (" + format_size(kToolOutputMaxBytes) + " limit)";
    }
    out += ". Use offset=" + std::to_string(next_offset) + " to continue.]";
  } else if (has_limit && end < total) {
    out = truncation.content;
    out += "\n\n[" + std::to_string(total - end) +
           " more lines in file. Use offset=" + std::to_string(end + 1) + " to continue.]";
  } else {
    out = truncation.content;
  }

  return agent::ToolResult{std::move(out), false, agent::Json::object()};
}

} // namespace pi::tool
