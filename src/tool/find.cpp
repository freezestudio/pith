#include "tool/find.hpp"
#include "base/fs.hpp"

#include "tool/fs.hpp"
#include "tool/glob.hpp"
#include "tool/walk.hpp"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace pi::tool {

namespace {

constexpr std::size_t kDefaultLimit = 1000;

// fd --glob 语义：不含 '/' 的模式匹配文件名；含 '/' 的模式相对搜索根匹配，
// 且默认允许出现在任意深度（隐式 `**/` 前缀）。
std::string normalize_pattern(std::string_view pattern) {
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

} // namespace

std::string_view FindTool::description() const noexcept {
  return "Search for files by glob pattern. Returns matching file paths relative to the "
         "search directory. Respects .gitignore. Output is truncated to 1000 results or "
         "50KB (whichever is hit first).";
}

agent::Json FindTool::parameters() const {
  return agent::Json::parse(R"json({
    "type": "object",
    "properties": {
      "pattern": {"type": "string", "description": "Glob pattern to match files, e.g. '*.ts', '**/*.json', or 'src/**/*.spec.ts'"},
      "path": {"type": "string", "description": "Directory to search in (default: current directory)"},
      "limit": {"type": "integer", "description": "Maximum number of results (default: 1000)"}
    },
    "required": ["pattern"]
  })json");
}

agent::ToolResult FindTool::execute(const agent::Json& arguments,
                                    const agent::ToolContext& context) {
  if (!arguments.contains("pattern") || !arguments["pattern"].is_string()) {
    return agent::ToolResult{"缺少 pattern 参数", true, agent::Json::object()};
  }
  const std::string raw_pattern = arguments["pattern"].get<std::string>();
  const std::string raw_path = arguments.value("path", ".");
  int raw_limit = arguments.value("limit", static_cast<int>(kDefaultLimit));

  const auto search_path = resolve_path(
      raw_path.empty() ? std::string_view{"."} : std::string_view{raw_path}, context.cwd);

  std::error_code ec;
  if (!std::filesystem::exists(search_path, ec) || ec) {
    return agent::ToolResult{"Path not found: " + pi::fs::to_utf8(search_path), true,
                             agent::Json::object()};
  }
  if (!std::filesystem::is_directory(search_path, ec) || ec) {
    return agent::ToolResult{"Not a directory: " + pi::fs::to_utf8(search_path), true,
                             agent::Json::object()};
  }

  const std::size_t limit = raw_limit < 1 ? 1 : static_cast<std::size_t>(raw_limit);
  const bool path_pattern = raw_pattern.find('/') != std::string::npos;
  const Glob matcher{normalize_pattern(raw_pattern)};

  std::vector<std::string> results;
  results.reserve(std::min<std::size_t>(limit, 256));
  std::size_t stored_bytes = 0;
  bool limit_reached = false;
  bool truncated = false;

  const bool completed = walk_tree(
      search_path,
      [&](const std::filesystem::path& relative, bool is_directory) {
        (void)is_directory;
        const std::string text = pi::fs::to_generic_utf8(relative);
        const bool matched =
            path_pattern ? matcher.matches(text) : matcher.matches(filename_of(text));
        if (!matched) {
          return true;
        }
        if (results.size() >= limit) {
          limit_reached = true;
          return false;
        }
        if (stored_bytes + text.size() + 1 > kToolOutputMaxBytes) {
          truncated = true;
          return false;
        }
        stored_bytes += text.size() + 1;
        results.push_back(text);
        return true;
      },
      WalkOptions{}, context.abort);

  if (!completed) {
    return agent::ToolResult{"Operation aborted", true, agent::Json::object()};
  }

  if (results.empty()) {
    if (truncated) {
      return agent::ToolResult{"[" + format_size(kToolOutputMaxBytes) + " limit reached]", false,
                               agent::Json::object()};
    }
    return agent::ToolResult{"No files found matching pattern", false, agent::Json::object()};
  }

  std::string output;
  for (std::size_t i = 0; i < results.size(); ++i) {
    if (i != 0) {
      output.push_back('\n');
    }
    output += results[i];
  }

  std::string notices;
  if (limit_reached) {
    notices += std::to_string(limit) +
               " results limit reached. Use limit=" + std::to_string(limit * 2) +
               " for more, or refine pattern";
  }
  if (truncated) {
    if (!notices.empty()) {
      notices += ". ";
    }
    notices += format_size(kToolOutputMaxBytes) + " limit reached";
  }
  if (!notices.empty()) {
    output += "\n\n[" + notices + "]";
  }

  return agent::ToolResult{std::move(output), false, agent::Json::object()};
}

} // namespace pi::tool
