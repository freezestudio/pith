#include "config/tool_filter.hpp"

#include "base/glob.hpp"

#include <algorithm>
#include <ranges>
#include <cstddef>

namespace pi::config {

namespace {

bool signed_entry(std::string_view entry) {
  return !entry.empty() && (entry.front() == '+' || entry.front() == '-');
}

std::string_view strip_sign(std::string_view entry) {
  return signed_entry(entry) ? entry.substr(1) : entry;
}

bool builtin_tool(std::string_view name) {
  // 只匹配内置七件套。MCP / 插件 / 扩展工具使用任意名称，不能靠“非 mcp__”
  // 反推：否则 --no-builtin-tools 会误删自定义工具（如插件 fake_echo）。
  // tool_search 属于 MCP/deferred 生态，同样保留，避免延迟工具不可达。
  static constexpr std::string_view kBuiltinTools[] = {"read", "write", "edit", "bash",
                                                       "grep", "find",  "ls"};
  return std::ranges::any_of(kBuiltinTools, [name](std::string_view item) {
    return item == name;
  });
}

} // namespace

std::vector<std::string> split_tool_list(std::string_view value) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start <= value.size()) {
    const std::size_t comma = value.find(',', start);
    const std::size_t end = comma == std::string_view::npos ? value.size() : comma;
    std::size_t begin = start;
    std::size_t stop = end;
    while (begin < stop && (value[begin] == ' ' || value[begin] == '\t')) {
      ++begin;
    }
    while (stop > begin && (value[stop - 1] == ' ' || value[stop - 1] == '\t')) {
      --stop;
    }
    if (stop > begin) {
      out.emplace_back(value.substr(begin, stop - begin));
    }
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  return out;
}

bool ToolFilter::allowed(std::string_view name) const {
  const bool builtin = builtin_tool(name);
  bool enabled = !no_tools && !(no_builtin_tools && builtin);

  if (!allow.empty()) {
    const bool explicit_list = std::ranges::any_of(
        allow, [](const std::string& entry) { return !signed_entry(entry); });
    if (explicit_list) {
      bool matched = false;
      bool keep_mcp = !no_tools;
      const bool mcp_tool = name.rfind("mcp__", 0) == 0;
      for (const auto& entry : allow) {
        if (!entry.empty() && entry.rfind("mcp__", 0) == 0) {
          keep_mcp = false;
        }
        if (pi::base::glob_match(strip_sign(entry), name)) {
          matched = true;
        }
      }
      // 显式白名单只额外保留 MCP 工具（pi 语义）；插件/扩展工具必须显式列出，
      // 否则 `--tools read,grep` 会静默暴露任意自定义工具。
      enabled = builtin ? matched : (mcp_tool ? (keep_mcp || matched) : matched);
    } else {
      for (const auto& entry : allow) {
        if (!signed_entry(entry)) {
          continue;
        }
        if (pi::base::glob_match(entry.substr(1), name)) {
          enabled = entry.front() == '+';
        }
      }
    }
  }

  for (const auto& entry : exclude) {
    if (pi::base::glob_match(entry, name)) {
      return false;
    }
  }
  return enabled;
}

bool ToolFilter::explicitly_allowed(std::string_view name) const {
  bool matched = false;
  for (const auto& entry : allow) {
    if (entry.empty()) {
      continue;
    }
    const std::string_view pattern = strip_sign(entry);
    if (!pi::base::glob_match(pattern, name)) {
      continue;
    }
    if (signed_entry(entry) && entry.front() == '-') {
      return false;
    }
    matched = true;
  }
  return matched;
}

} // namespace pi::config
