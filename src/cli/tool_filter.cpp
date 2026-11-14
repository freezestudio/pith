#include "cli/tool_filter.hpp"

#include <algorithm>
#include <cstddef>

namespace pi::cli {

namespace {

bool signed_entry(std::string_view entry) {
  return !entry.empty() && (entry.front() == '+' || entry.front() == '-');
}

std::string_view strip_sign(std::string_view entry) {
  return signed_entry(entry) ? entry.substr(1) : entry;
}

bool builtin_tool(std::string_view name) {
  return name.rfind("mcp__", 0) != 0;
}

} // namespace

bool glob_match(std::string_view pattern, std::string_view text) {
  std::size_t p = 0;
  std::size_t t = 0;
  std::size_t star = std::string_view::npos;
  std::size_t mark = 0;
  while (t < text.size()) {
    if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
      ++p;
      ++t;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      mark = t;
    } else if (star != std::string_view::npos) {
      p = star + 1;
      t = ++mark;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') {
    ++p;
  }
  return p == pattern.size();
}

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
    const bool explicit_list = std::any_of(
        allow.begin(), allow.end(), [](const std::string& entry) { return !signed_entry(entry); });
    if (explicit_list) {
      bool matched = false;
      bool keep_mcp = !no_tools;
      for (const auto& entry : allow) {
        if (!entry.empty() && entry.rfind("mcp__", 0) == 0) {
          keep_mcp = false;
        }
        if (glob_match(strip_sign(entry), name)) {
          matched = true;
        }
      }
      enabled = builtin ? matched : (keep_mcp || matched);
    } else {
      for (const auto& entry : allow) {
        if (!signed_entry(entry)) {
          continue;
        }
        if (glob_match(entry.substr(1), name)) {
          enabled = entry.front() == '+';
        }
      }
    }
  }

  for (const auto& entry : exclude) {
    if (glob_match(entry, name)) {
      return false;
    }
  }
  return enabled;
}

} // namespace pi::cli
