#include "tool/ls.hpp"
#include "base/fs.hpp"

#include "tool/fs.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace pi::tool {

namespace {

constexpr std::size_t kDefaultLimit = 500;

std::string lowercase_ascii(std::string_view text) {
  std::string out{text};
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

} // namespace

std::string_view LsTool::description() const noexcept {
  return "List directory contents. Returns entries sorted alphabetically, with '/' suffix "
         "for directories. Includes dotfiles. Output is truncated to 500 entries or 50KB "
         "(whichever is hit first).";
}

agent::Json LsTool::parameters() const {
  return agent::Json::parse(R"json({
    "type": "object",
    "properties": {
      "path": {"type": "string", "description": "Directory to list (default: current directory)"},
      "limit": {"type": "integer", "description": "Maximum number of entries to return (default: 500)"}
    }
  })json");
}

agent::ToolResult LsTool::execute(const agent::Json& arguments, const agent::ToolContext& context) {
  const std::string raw_path = arguments.value("path", ".");
  int raw_limit = arguments.value("limit", static_cast<int>(kDefaultLimit));

  const auto dir = resolve_path(
      raw_path.empty() ? std::string_view{"."} : std::string_view{raw_path}, context.cwd);

  std::error_code ec;
  if (!std::filesystem::exists(dir, ec) || ec) {
    return agent::ToolResult{"Path not found: " + pi::fs::to_utf8(dir), true, agent::Json::object()};
  }
  if (!std::filesystem::is_directory(dir, ec) || ec) {
    return agent::ToolResult{"Not a directory: " + pi::fs::to_utf8(dir), true, agent::Json::object()};
  }

  const std::size_t limit = raw_limit < 1 ? 1 : static_cast<std::size_t>(raw_limit);

  std::vector<std::string> names;
  std::filesystem::directory_iterator it(
      dir, std::filesystem::directory_options::skip_permission_denied, ec);
  if (ec) {
    return agent::ToolResult{"Cannot read directory: " + ec.message(), true, agent::Json::object()};
  }
  const std::filesystem::directory_iterator end;
  while (it != end) {
    if (context.abort != nullptr && context.abort->load()) {
      return agent::ToolResult{"Operation aborted", true, agent::Json::object()};
    }
    names.push_back(pi::fs::to_utf8(it->path().filename()));
    it.increment(ec);
    if (ec) {
      return agent::ToolResult{"Cannot read directory: " + ec.message(), true,
                               agent::Json::object()};
    }
  }

  std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
    const std::string lower_a = lowercase_ascii(a);
    const std::string lower_b = lowercase_ascii(b);
    if (lower_a != lower_b) {
      return lower_a < lower_b;
    }
    return a < b;
  });

  std::vector<std::string> results;
  results.reserve(std::min<std::size_t>(names.size(), limit));
  bool entry_limit_reached = false;
  for (const auto& name : names) {
    if (results.size() >= limit) {
      entry_limit_reached = true;
      break;
    }

    std::error_code stat_ec;
    const bool is_dir = std::filesystem::is_directory(dir / name, stat_ec);
    if (stat_ec) {
      // 无法 stat 的条目直接跳过（与 pi 一致）。
      continue;
    }
    results.push_back(is_dir ? name + "/" : name);
  }

  if (results.empty()) {
    return agent::ToolResult{"(empty directory)", false, agent::Json::object()};
  }

  std::string joined;
  for (std::size_t i = 0; i < results.size(); ++i) {
    if (i != 0) {
      joined.push_back('\n');
    }
    joined += results[i];
  }

  const TruncatedHead truncation = truncate_head(joined);
  std::string output = truncation.content;

  std::string notices;
  if (entry_limit_reached) {
    notices += std::to_string(limit) +
               " entries limit reached. Use limit=" + std::to_string(limit * 2) + " for more";
  }
  if (truncation.truncated) {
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
