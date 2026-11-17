#include "tool/edit.hpp"

#include "tool/diff.hpp"
#include "tool/fs.hpp"
#include "tool_api/sandbox.hpp"

#include "base/utf8.hpp"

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

void append_utf8(std::string& out, char32_t cp) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

// 与 pi 的 normalizeForFuzzyMatch 接近：去行尾空白、智能引号/破折号/特殊空格
// 归一到 ASCII，并处理全角 ASCII。未实现完整的 NFKC（C++ 标准库没有）。
std::string normalize_for_fuzzy(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  std::size_t line_start = 0;
  const auto trim_line_end = [&] {
    while (out.size() > line_start && (out.back() == ' ' || out.back() == '\t')) {
      out.pop_back();
    }
  };

  std::size_t i = 0;
  while (i < text.size()) {
    const pi::utf8::Decoded decoded = pi::utf8::decode(text, i);
    if (decoded.length == 0) {
      break;
    }
    i += decoded.length;
    char32_t cp = decoded.codepoint;
    if (cp == '\n') {
      trim_line_end();
      out.push_back('\n');
      line_start = out.size();
      continue;
    }
    switch (cp) {
    case 0x2018:
    case 0x2019:
    case 0x201A:
    case 0x201B:
      cp = '\'';
      break;
    case 0x201C:
    case 0x201D:
    case 0x201E:
    case 0x201F:
      cp = '"';
      break;
    case 0x2010:
    case 0x2011:
    case 0x2012:
    case 0x2013:
    case 0x2014:
    case 0x2015:
    case 0x2212:
      cp = '-';
      break;
    case 0x00A0:
    case 0x202F:
    case 0x205F:
    case 0x3000:
      cp = ' ';
      break;
    default:
      if (cp >= 0x2002 && cp <= 0x200A) {
        cp = ' ';
      } else if (cp >= 0xFF01 && cp <= 0xFF5E) {
        cp -= 0xFEE0;
      }
      break;
    }
    append_utf8(out, cp);
  }
  while (out.size() > line_start && (out.back() == ' ' || out.back() == '\t')) {
    out.pop_back();
  }
  return out;
}

std::vector<std::size_t> line_starts(std::string_view text) {
  std::vector<std::size_t> starts{0};
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\n' && i + 1 < text.size()) {
      starts.push_back(i + 1);
    }
  }
  return starts;
}

std::size_t line_of_offset(const std::vector<std::size_t>& starts, std::size_t offset) {
  if (starts.empty()) {
    return 0;
  }
  const auto it = std::upper_bound(starts.begin(), starts.end(), offset);
  if (it == starts.begin()) {
    return 0;
  }
  return static_cast<std::size_t>(it - starts.begin() - 1);
}

std::size_t line_block_end(const std::vector<std::size_t>& starts, std::size_t line,
                           std::size_t text_size) {
  return line + 1 < starts.size() ? starts[line + 1] : text_size;
}

struct AppliedEdits {
  bool ok = false;
  std::string error;
  std::string updated;
  std::vector<Replacement> replacements;
};

AppliedEdits apply_edits(std::string_view normalized, const std::vector<EditInput>& edits,
                         const std::string& display_path) {
  AppliedEdits result;
  std::vector<std::string> old_texts;
  std::vector<std::string> new_texts;
  old_texts.reserve(edits.size());
  new_texts.reserve(edits.size());

  bool all_exact = true;
  for (const auto& edit : edits) {
    std::string old_text = normalize_to_lf(edit.old_text);
    if (old_text.empty()) {
      result.error = empty_old_text_error(display_path, edit.index, edits.size());
      return result;
    }
    if (normalized.find(old_text) == std::string_view::npos) {
      all_exact = false;
    }
    old_texts.push_back(std::move(old_text));
    new_texts.push_back(normalize_to_lf(edit.new_text));
  }

  if (all_exact) {
    for (std::size_t i = 0; i < edits.size(); ++i) {
      const std::size_t first = normalized.find(old_texts[i]);
      const std::size_t occurrences = count_occurrences(normalized, old_texts[i]);
      if (occurrences > 1) {
        result.error = duplicate_error(display_path, edits[i].index, edits.size(), occurrences);
        return result;
      }
      result.replacements.push_back(
          Replacement{first, old_texts[i].size(), new_texts[i], edits[i].index});
    }
  } else {
    const std::string fuzzy_base = normalize_for_fuzzy(normalized);
    const std::vector<std::size_t> fuzzy_starts = line_starts(fuzzy_base);
    const std::vector<std::size_t> original_starts = line_starts(normalized);
    if (fuzzy_starts.size() != original_starts.size()) {
      result.error = "无法在保留行结构的情况下进行模糊匹配: " + display_path;
      return result;
    }

    struct FuzzyMatch {
      std::size_t edit_index = 0;
      std::size_t match_index = 0;
      std::size_t match_length = 0;
      std::size_t start_line = 0;
      std::size_t end_line = 0;
      std::string new_text;
    };
    std::vector<FuzzyMatch> matches;
    matches.reserve(edits.size());
    for (std::size_t i = 0; i < edits.size(); ++i) {
      const std::string fuzzy_old = normalize_for_fuzzy(old_texts[i]);
      if (fuzzy_old.empty()) {
        result.error = empty_old_text_error(display_path, edits[i].index, edits.size());
        return result;
      }
      const std::size_t first = fuzzy_base.find(fuzzy_old);
      if (first == std::string::npos) {
        result.error = not_found_error(display_path, edits[i].index, edits.size());
        return result;
      }
      const std::size_t occurrences = count_occurrences(fuzzy_base, fuzzy_old);
      if (occurrences > 1) {
        result.error = duplicate_error(display_path, edits[i].index, edits.size(), occurrences);
        return result;
      }
      const std::size_t end_offset = first + fuzzy_old.size() - 1;
      FuzzyMatch match;
      match.edit_index = edits[i].index;
      match.match_index = first;
      match.match_length = fuzzy_old.size();
      match.start_line = line_of_offset(fuzzy_starts, first);
      match.end_line = line_of_offset(fuzzy_starts, end_offset);
      match.new_text = new_texts[i];
      matches.push_back(std::move(match));
    }

    std::sort(matches.begin(), matches.end(), [](const FuzzyMatch& a, const FuzzyMatch& b) {
      return a.start_line < b.start_line ||
             (a.start_line == b.start_line && a.match_index < b.match_index);
    });

    for (std::size_t i = 1; i < matches.size(); ++i) {
      if (matches[i].match_index < matches[i - 1].match_index + matches[i - 1].match_length) {
        result.error = "edits[" + std::to_string(matches[i - 1].edit_index) + "] and edits[" +
                       std::to_string(matches[i].edit_index) + "] overlap in " + display_path +
                       ". Merge them into one edit or target disjoint regions.";
        return result;
      }
    }

    std::size_t index = 0;
    while (index < matches.size()) {
      const std::size_t group_start_line = matches[index].start_line;
      std::size_t group_end_line = matches[index].end_line;
      std::size_t group_end = index + 1;
      while (group_end < matches.size() && matches[group_end].start_line <= group_end_line) {
        group_end_line = std::max(group_end_line, matches[group_end].end_line);
        ++group_end;
      }

      const std::size_t fuzzy_block_start = fuzzy_starts[group_start_line];
      const std::size_t fuzzy_block_end =
          line_block_end(fuzzy_starts, group_end_line, fuzzy_base.size());
      std::string block = fuzzy_base.substr(fuzzy_block_start, fuzzy_block_end - fuzzy_block_start);
      for (std::size_t i = group_end; i > index; --i) {
        const FuzzyMatch& match = matches[i - 1];
        const std::size_t relative = match.match_index - fuzzy_block_start;
        block.replace(relative, match.match_length, match.new_text);
      }

      const std::size_t original_start = original_starts[group_start_line];
      const std::size_t original_end =
          line_block_end(original_starts, group_end_line, normalized.size());
      result.replacements.push_back(Replacement{original_start, original_end - original_start,
                                                block, matches[index].edit_index});
      index = group_end;
    }
  }

  std::sort(
      result.replacements.begin(), result.replacements.end(),
      [](const Replacement& a, const Replacement& b) { return a.match_index < b.match_index; });
  for (std::size_t i = 1; i < result.replacements.size(); ++i) {
    const auto& previous = result.replacements[i - 1];
    const auto& current = result.replacements[i];
    if (previous.match_index + previous.match_length > current.match_index) {
      result.error = "edits[" + std::to_string(previous.edit_index) + "] and edits[" +
                     std::to_string(current.edit_index) + "] overlap in " + display_path +
                     ". Merge them into one edit or target disjoint regions.";
      return result;
    }
  }

  result.updated = std::string{normalized};
  for (auto it = result.replacements.rbegin(); it != result.replacements.rend(); ++it) {
    result.updated.replace(it->match_index, it->match_length, it->new_text);
  }
  result.ok = true;
  return result;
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
  if (const auto denied = check_write_path(path, context.sandbox)) {
    return agent::ToolResult{*denied, true, agent::Json::object()};
  }
  auto text_result = read_text_file(path);
  if (!text_result) {
    return agent::ToolResult{text_result.error().message, true, agent::Json::object()};
  }
  std::string text = std::move(*text_result);
  if (text.find('\0') != std::string::npos) {
    return agent::ToolResult{"文件包含二进制内容，无法编辑: " + path.native(), true,
                             agent::Json::object()};
  }

  SplitBom split = split_bom(std::move(text));
  const std::string normalized = normalize_to_lf(split.content);

  AppliedEdits applied = apply_edits(normalized, edits, path.native());
  if (!applied.ok) {
    return agent::ToolResult{applied.error, true, agent::Json::object()};
  }
  if (applied.updated == normalized) {
    return agent::ToolResult{no_change_error(path.native(), edits.size()), true,
                             agent::Json::object()};
  }

  const std::string final_content =
      split.content == normalized
          ? split.bom + applied.updated
          : split.bom + apply_replacements_to_original(split.content, applied.replacements);

  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return agent::ToolResult{"无法写入文件: " + path.native(), true, agent::Json::object()};
  }
  out.write(final_content.data(), static_cast<std::streamsize>(final_content.size()));
  out.flush();
  if (!out) {
    return agent::ToolResult{"写入文件失败: " + path.native(), true, agent::Json::object()};
  }

  agent::Json details = agent::Json::object();
  const DiffResult diff = unified_diff(normalized, applied.updated, path.native());
  if (!diff.unified.empty()) {
    details["diff"] = diff.unified;
    details["firstChangedLine"] = diff.first_changed_line;
    if (!diff.complete) {
      details["diffIncomplete"] = true;
    }
  }

  return agent::ToolResult{"Successfully replaced " + std::to_string(edits.size()) +
                               " block(s) in " + path.native() + ".",
                           false, std::move(details)};
}

} // namespace pi::tool
