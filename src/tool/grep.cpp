#include "tool/grep.hpp"
#include "base/fs.hpp"

#include "tool/fs.hpp"
#include "tool/glob.hpp"
#include "tool/walk.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <regex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace pi::tool {

namespace {

constexpr std::size_t kDefaultLimit = 100;
constexpr std::size_t kMaxLineChars = 500;
constexpr std::size_t kMaxFileBytes = 50ULL * 1024 * 1024;
constexpr std::size_t kBinaryProbeBytes = 8 * 1024;

bool is_binary(std::string_view data) {
  const std::size_t probe = std::min(data.size(), kBinaryProbeBytes);
  return data.substr(0, probe).find('\0') != std::string_view::npos;
}

bool contains_ascii_icase(std::string_view haystack, std::string_view lowered_needle) {
  if (lowered_needle.empty()) {
    return true;
  }
  if (lowered_needle.size() > haystack.size()) {
    return false;
  }
  const std::size_t last = haystack.size() - lowered_needle.size();
  for (std::size_t i = 0; i <= last; ++i) {
    bool matched = true;
    for (std::size_t j = 0; j < lowered_needle.size(); ++j) {
      if (static_cast<char>(std::tolower(static_cast<unsigned char>(haystack[i + j]))) !=
          lowered_needle[j]) {
        matched = false;
        break;
      }
    }
    if (matched) {
      return true;
    }
  }
  return false;
}

std::string lowercase_ascii(std::string_view text) {
  std::string out{text};
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

struct Matcher {
  bool literal = false;
  bool ignore_case = false;
  std::string needle;
  std::regex regex;

  [[nodiscard]] bool matches(std::string_view line) const {
    if (literal) {
      return ignore_case ? contains_ascii_icase(line, needle)
                         : line.find(needle) != std::string_view::npos;
    }
    return std::regex_search(line.begin(), line.end(), regex);
  }
};

struct OutputSink {
  std::vector<std::string> lines;
  std::size_t bytes = 0;
  bool truncated = false;
  bool lines_truncated = false;

  bool add(std::string line) {
    if (bytes + line.size() + 1 > kToolOutputMaxBytes) {
      truncated = true;
      return false;
    }
    bytes += line.size() + 1;
    lines.push_back(std::move(line));
    return true;
  }
};

std::vector<std::string_view> split_lines(std::string_view data) {
  std::vector<std::string_view> lines;
  std::size_t start = 0;
  while (start <= data.size()) {
    const std::size_t end = data.find('\n', start);
    const std::size_t stop = end == std::string_view::npos ? data.size() : end;
    std::string_view line = data.substr(start, stop - start);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    lines.push_back(line);
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  // 末尾换行不产生额外的空行。
  if (!lines.empty() && lines.back().empty() && data.ends_with('\n')) {
    lines.pop_back();
  }
  return lines;
}

// fd --glob 语义：不含 '/' 匹配文件名；含 '/' 相对搜索根匹配（隐式 `**/`）。
std::string normalize_glob(std::string_view pattern) {
  std::string text{pattern};
  if (text.find('/') == std::string::npos) {
    return text;
  }
  if (text.starts_with('/')) {
    return text.substr(1);
  }
  if (text.starts_with("**/") || text == "**") {
    return text;
  }
  return "**/" + text;
}

std::string_view filename_of(std::string_view path) {
  const auto slash = path.find_last_of("/\\");
  return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

std::size_t context_end(std::size_t line, std::size_t context, std::size_t line_count) {
  if (line_count == 0) {
    return 0;
  }
  if (context >= line_count - 1 - line) {
    return line_count - 1;
  }
  return line + context;
}

} // namespace

std::string_view GrepTool::description() const noexcept {
  return "Search file contents for a pattern. Returns matching lines with file paths and "
         "line numbers. Respects .gitignore. Output is truncated to 100 matches or 50KB "
         "(whichever is hit first). Long lines are truncated to 500 chars.";
}

agent::Json GrepTool::parameters() const {
  return agent::Json::parse(R"json({
    "type": "object",
    "properties": {
      "pattern": {"type": "string", "description": "Search pattern (regex or literal string)"},
      "path": {"type": "string", "description": "Directory or file to search (default: current directory)"},
      "glob": {"type": "string", "description": "Filter files by glob pattern, relative to path, e.g. '*.ts', 'src/**/*.ts' or '**/*.spec.ts'. A pattern without '/' matches file names at any depth"},
      "ignoreCase": {"type": "boolean", "description": "Case-insensitive search (default: false)"},
      "literal": {"type": "boolean", "description": "Treat pattern as literal string instead of regex (default: false)"},
      "context": {"type": "integer", "description": "Number of lines to show before and after each match (default: 0)"},
      "limit": {"type": "integer", "description": "Maximum number of matches to return (default: 100)"}
    },
    "required": ["pattern"]
  })json");
}

agent::ToolResult GrepTool::execute(const agent::Json& arguments,
                                    const agent::ToolContext& context) {
  if (!arguments.contains("pattern") || !arguments["pattern"].is_string()) {
    return agent::ToolResult{"缺少 pattern 参数", true, agent::Json::object()};
  }

  const std::string pattern = arguments["pattern"].get<std::string>();
  const std::string raw_path = arguments.value("path", ".");
  const std::string raw_glob = arguments.value("glob", "");
  const bool ignore_case = arguments.value("ignoreCase", false);
  const bool literal = arguments.value("literal", false);
  const int raw_context = arguments.value("context", 0);
  const int raw_limit = arguments.value("limit", static_cast<int>(kDefaultLimit));

  const auto search_path = resolve_path(
      raw_path.empty() ? std::string_view{"."} : std::string_view{raw_path}, context.cwd);

  std::error_code ec;
  if (!std::filesystem::exists(search_path, ec) || ec) {
    return agent::ToolResult{"Path not found: " + pi::fs::to_utf8(search_path), true,
                             agent::Json::object()};
  }
  const bool is_directory = std::filesystem::is_directory(search_path, ec) && !ec;

  Matcher matcher;
  matcher.literal = literal;
  matcher.ignore_case = ignore_case;
  if (literal) {
    matcher.needle = ignore_case ? lowercase_ascii(pattern) : pattern;
  } else {
    auto flags = std::regex::ECMAScript | std::regex::optimize;
    if (ignore_case) {
      flags |= std::regex::icase;
    }
    try {
      matcher.regex = std::regex(pattern, flags);
    } catch (const std::regex_error& e) {
      return agent::ToolResult{"Invalid regex: " + std::string{e.what()}, true,
                               agent::Json::object()};
    }
  }

  const std::size_t limit = raw_limit < 1 ? 1 : static_cast<std::size_t>(raw_limit);
  const std::size_t context_lines = raw_context < 0 ? 0 : static_cast<std::size_t>(raw_context);

  const bool has_glob = !raw_glob.empty();
  const bool glob_path_pattern = raw_glob.find('/') != std::string::npos;
  const Glob file_glob = has_glob ? Glob{normalize_glob(raw_glob)} : Glob{""};

  OutputSink sink;
  std::size_t match_count = 0;
  bool limit_reached = false;
  bool aborted = false;

  auto process_file = [&](std::string_view display_path,
                          const std::filesystem::path& absolute_path) -> bool {
    auto data_result = read_text_file(absolute_path);
    if (!data_result || data_result->size() > kMaxFileBytes || is_binary(*data_result)) {
      return true;
    }
    const std::string& data = *data_result;

    const std::vector<std::string_view> lines = split_lines(data);
    std::vector<std::size_t> matches;
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (matcher.matches(lines[i])) {
        matches.push_back(i);
      }
    }
    if (matches.empty()) {
      return true;
    }

    auto emit = [&](std::size_t index, bool is_match) {
      std::string text = truncate_chars(lines[index], kMaxLineChars);
      if (text.size() != lines[index].size()) {
        sink.lines_truncated = true;
      }
      std::string line{display_path};
      line += is_match ? ':' : '-';
      line += std::to_string(index + 1);
      line += is_match ? ": " : "- ";
      line += text;
      return sink.add(std::move(line));
    };

    std::size_t last_emitted = std::string::npos;
    std::size_t last_match = std::string::npos;

    for (const std::size_t match : matches) {
      if (match_count >= limit) {
        limit_reached = true;
        // 保留最后一个允许匹配的尾部上下文，然后停止。
        const std::size_t from = last_emitted == std::string::npos ? 0 : last_emitted + 1;
        std::size_t to = context_end(last_match, context_lines, lines.size());
        if (match > 0) {
          to = std::min(to, match - 1);
        }
        for (std::size_t i = from; i <= to && i < lines.size(); ++i) {
          if (!emit(i, false)) {
            return false;
          }
        }
        return false;
      }

      const std::size_t window_start = context_lines >= match ? 0 : match - context_lines;
      const std::size_t from = last_emitted == std::string::npos
                                   ? window_start
                                   : std::max(last_emitted + 1, window_start);
      for (std::size_t i = from; i < match; ++i) {
        if (!emit(i, false)) {
          return false;
        }
      }
      if (!emit(match, true)) {
        return false;
      }
      ++match_count;
      last_emitted = match;
      last_match = match;
    }

    if (last_match != std::string::npos) {
      const std::size_t to = context_end(last_match, context_lines, lines.size());
      for (std::size_t i = last_emitted + 1; i <= to && i < lines.size(); ++i) {
        if (!emit(i, false)) {
          return false;
        }
      }
    }
    return true;
  };

  if (is_directory) {
    const bool completed = walk_tree(
        search_path,
        [&](const std::filesystem::path& relative, bool is_dir) {
          if (is_dir) {
            return true;
          }
          const std::string relative_text = pi::fs::to_generic_utf8(relative);
          if (has_glob) {
            const bool matched = glob_path_pattern ? file_glob.matches(relative_text)
                                                   : file_glob.matches(filename_of(relative_text));
            if (!matched) {
              return true;
            }
          }
          return process_file(relative_text, search_path / relative);
        },
        WalkOptions{}, context.abort);
    aborted = !completed;
  } else {
    // 单文件搜索沿用文件名作为展示路径。
    process_file(filename_of(pi::fs::to_generic_utf8(search_path)), search_path);
    if (context.abort != nullptr && context.abort->load()) {
      aborted = true;
    }
  }

  if (aborted) {
    return agent::ToolResult{"Operation aborted", true, agent::Json::object()};
  }

  if (match_count == 0) {
    if (sink.truncated) {
      return agent::ToolResult{"[" + format_size(kToolOutputMaxBytes) + " limit reached]", false,
                               agent::Json::object()};
    }
    return agent::ToolResult{"No matches found", false, agent::Json::object()};
  }

  std::string output;
  for (std::size_t i = 0; i < sink.lines.size(); ++i) {
    if (i != 0) {
      output.push_back('\n');
    }
    output += sink.lines[i];
  }

  std::string notices;
  if (limit_reached) {
    notices += std::to_string(limit) +
               " matches limit reached. Use limit=" + std::to_string(limit * 2) +
               " for more, or refine pattern";
  }
  if (sink.truncated) {
    if (!notices.empty()) {
      notices += ". ";
    }
    notices += format_size(kToolOutputMaxBytes) + " limit reached";
  }
  if (sink.lines_truncated) {
    if (!notices.empty()) {
      notices += ". ";
    }
    notices += "Some lines truncated to " + std::to_string(kMaxLineChars) +
               " chars. Use read tool to see full lines";
  }
  if (!notices.empty()) {
    output += "\n\n[" + notices + "]";
  }

  return agent::ToolResult{std::move(output), false, agent::Json::object()};
}

} // namespace pi::tool
