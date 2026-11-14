#include "tool/edit.hpp"

#include "tool/fs.hpp"

#include <algorithm>
#include <cstddef>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::tool {

namespace {

struct EditInput {
  std::string old_text;
  std::string new_text;
  std::size_t index = 0;
};

struct Replacement {
  std::size_t match_index = 0;
  std::size_t match_length = 0;
  std::string new_text;
  std::size_t edit_index = 0;
};

struct SplitBom {
  std::string bom;
  std::string content;
};

SplitBom split_bom(std::string text) {
  SplitBom out;
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
    out.bom = text.substr(0, 3);
    out.content = text.substr(3);
  } else {
    out.content = std::move(text);
  }
  return out;
}

std::string normalize_to_lf(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      out.push_back('\n');
      if (i + 1 < text.size() && text[i + 1] == '\n') {
        ++i;
      }
    } else {
      out.push_back(text[i]);
    }
  }
  return out;
}

std::size_t count_occurrences(std::string_view text, std::string_view needle) {
  if (needle.empty()) {
    return 0;
  }
  std::size_t count = 0;
  std::size_t position = 0;
  while ((position = text.find(needle, position)) != std::string_view::npos) {
    ++count;
    position += needle.size();
  }
  return count;
}

std::string_view line_ending_at(std::string_view content, std::size_t offset) {
  std::size_t line_feed = content.find('\n', offset);
  if (line_feed == std::string_view::npos) {
    line_feed = content.rfind('\n', offset);
  }
  if (line_feed == std::string_view::npos) {
    return content.find('\r') == std::string_view::npos ? "\n" : "\r";
  }
  return line_feed > 0 && content[line_feed - 1] == '\r' ? "\r\n" : "\n";
}

// 把在 LF 规范化文本里匹配到的替换映射回原始文本，未触碰的行保留原行尾。
std::string apply_replacements_to_original(std::string_view original,
                                           const std::vector<Replacement>& replacements) {
  std::size_t crlf_before = 0;
  std::size_t next_crlf = original.find("\r\n");
  auto to_original = [&](std::size_t offset) {
    while (next_crlf != std::string_view::npos && next_crlf - crlf_before < offset) {
      ++crlf_before;
      next_crlf = original.find("\r\n", next_crlf + 2);
    }
    return offset + crlf_before;
  };

  std::string out;
  out.reserve(original.size() + 32);
  bool ends_with_cr = false;

  auto push = [&](std::string_view part) {
    if (part.empty()) {
      return;
    }
    if (ends_with_cr && part.front() == '\n') {
      out.push_back('\n');
    }
    out.append(part);
    ends_with_cr = part.back() == '\r';
  };

  std::size_t position = 0;
  for (const auto& replacement : replacements) {
    const std::size_t start = to_original(replacement.match_index);
    push(original.substr(position, start - position));

    const std::string_view ending = line_ending_at(original, start);
    std::string new_text = replacement.new_text;
    if (ending != "\n") {
      std::string converted;
      converted.reserve(new_text.size());
      for (char c : new_text) {
        if (c == '\n') {
          converted.append(ending);
        } else {
          converted.push_back(c);
        }
      }
      new_text = std::move(converted);
    }
    push(new_text);

    position = to_original(replacement.match_index + replacement.match_length);
  }
  push(original.substr(position));
  return out;
}

bool parse_edits(const agent::Json& arguments, std::vector<EditInput>& edits, std::string& error) {
  const auto it = arguments.find("edits");
  if (it == arguments.end() || !it->is_array() || it->empty()) {
    error = "edits 必须是非空数组";
    return false;
  }
  std::size_t index = 0;
  for (const auto& edit : *it) {
    if (!edit.is_object()) {
      error = "edits 的元素必须是对象";
      return false;
    }
    if (!edit.contains("oldText") || !edit["oldText"].is_string() || !edit.contains("newText") ||
        !edit["newText"].is_string()) {
      error = "edits[" + std::to_string(index) + "] 的 oldText/newText 必须是字符串";
      return false;
    }
    edits.push_back(
        EditInput{edit["oldText"].get<std::string>(), edit["newText"].get<std::string>(), index});
    ++index;
  }
  return true;
}

std::string empty_old_text_error(std::string_view path, std::size_t edit_index,
                                 std::size_t total_edits) {
  if (total_edits == 1) {
    return "oldText must not be empty in " + std::string{path} + ".";
  }
  return "edits[" + std::to_string(edit_index) + "].oldText must not be empty in " +
         std::string{path} + ".";
}

std::string not_found_error(std::string_view path, std::size_t edit_index,
                            std::size_t total_edits) {
  if (total_edits == 1) {
    return "Could not find the exact text in " + std::string{path} +
           ". The old text must match exactly including all whitespace and newlines.";
  }
  return "Could not find edits[" + std::to_string(edit_index) + "] in " + std::string{path} +
         ". The oldText must match exactly including all whitespace and newlines.";
}

std::string duplicate_error(std::string_view path, std::size_t edit_index, std::size_t total_edits,
                            std::size_t occurrences) {
  const std::string count = std::to_string(occurrences);
  if (total_edits == 1) {
    return "Found " + count + " occurrences of the text in " + std::string{path} +
           ". The text must be unique. Please provide more context to make it unique.";
  }
  return "Found " + count + " occurrences of edits[" + std::to_string(edit_index) + "] in " +
         std::string{path} +
         ". Each oldText must be unique. Please provide more context to make it unique.";
}

std::string no_change_error(std::string_view path, std::size_t total_edits) {
  if (total_edits == 1) {
    return "No changes made to " + std::string{path} +
           ". The replacement produced identical content. This might indicate an issue with "
           "special characters or the text not existing as expected.";
  }
  return "No changes made to " + std::string{path} +
         ". The replacements produced identical content.";
}

} // namespace

std::string_view EditTool::description() const noexcept {
  return "Edit a single file using exact text replacement. Every edits[].oldText must match a "
         "unique, non-overlapping region of the original file. If two changes affect the same "
         "block or nearby lines, merge them into one edit instead of emitting overlapping edits. "
         "Do not include large unchanged regions just to connect distant changes.";
}

agent::Json EditTool::parameters() const {
  return agent::Json::parse(R"json({
    "type": "object",
    "properties": {
      "path": {"type": "string", "description": "File path (absolute, ~/..., or relative to cwd)"},
      "edits": {
        "type": "array",
        "description": "One or more targeted replacements. Each edit is matched against the original file, not incrementally. Do not include overlapping or nested edits.",
        "items": {
          "type": "object",
          "properties": {
            "oldText": {"type": "string", "description": "Exact text for one targeted replacement. It must be unique in the original file and must not overlap with any other edits[].oldText in the same call."},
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

  std::vector<EditInput> edits;
  std::string parse_error;
  if (!parse_edits(arguments, edits, parse_error)) {
    return agent::ToolResult{parse_error, true, agent::Json::object()};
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

  SplitBom split = split_bom(std::move(text));
  const std::string normalized = normalize_to_lf(split.content);

  std::vector<Replacement> replacements;
  replacements.reserve(edits.size());
  for (const auto& edit : edits) {
    const std::string old_text = normalize_to_lf(edit.old_text);
    const std::string new_text = normalize_to_lf(edit.new_text);
    if (old_text.empty()) {
      return agent::ToolResult{empty_old_text_error(path.native(), edit.index, edits.size()), true,
                               agent::Json::object()};
    }

    const std::size_t first = normalized.find(old_text);
    if (first == std::string::npos) {
      return agent::ToolResult{not_found_error(path.native(), edit.index, edits.size()), true,
                               agent::Json::object()};
    }
    const std::size_t occurrences = count_occurrences(normalized, old_text);
    if (occurrences > 1) {
      return agent::ToolResult{
          duplicate_error(path.native(), edit.index, edits.size(), occurrences), true,
          agent::Json::object()};
    }

    replacements.push_back(Replacement{first, old_text.size(), new_text, edit.index});
  }

  std::sort(
      replacements.begin(), replacements.end(),
      [](const Replacement& a, const Replacement& b) { return a.match_index < b.match_index; });
  for (std::size_t i = 1; i < replacements.size(); ++i) {
    const auto& previous = replacements[i - 1];
    const auto& current = replacements[i];
    if (previous.match_index + previous.match_length > current.match_index) {
      return agent::ToolResult{"edits[" + std::to_string(previous.edit_index) + "] and edits[" +
                                   std::to_string(current.edit_index) + "] overlap in " +
                                   path.native() +
                                   ". Merge them into one edit or target disjoint regions.",
                               true, agent::Json::object()};
    }
  }

  std::string updated;
  std::size_t position = 0;
  for (const auto& replacement : replacements) {
    updated.append(normalized, position, replacement.match_index - position);
    updated += replacement.new_text;
    position = replacement.match_index + replacement.match_length;
  }
  updated.append(normalized, position, std::string::npos);

  if (updated == normalized) {
    return agent::ToolResult{no_change_error(path.native(), edits.size()), true,
                             agent::Json::object()};
  }

  const std::string final_content =
      split.content == normalized
          ? split.bom + updated
          : split.bom + apply_replacements_to_original(split.content, replacements);

  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return agent::ToolResult{"无法写入文件: " + path.native(), true, agent::Json::object()};
  }
  out.write(final_content.data(), static_cast<std::streamsize>(final_content.size()));
  out.flush();
  if (!out) {
    return agent::ToolResult{"写入文件失败: " + path.native(), true, agent::Json::object()};
  }

  return agent::ToolResult{"Successfully replaced " + std::to_string(edits.size()) +
                               " block(s) in " + path.native() + ".",
                           false, agent::Json::object()};
}

} // namespace pi::tool
