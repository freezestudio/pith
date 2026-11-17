#include "tui/format.hpp"

#include "util/utf8.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace pi::tui {

namespace {

std::string one_line(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    out.push_back(c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
  }
  return out;
}

std::string clip_codepoints(std::string_view text, std::size_t max_chars) {
  std::size_t count = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if ((static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) {
      continue;
    }
    if (count == max_chars) {
      return std::string{text.substr(0, i)} + "\u2026";
    }
    ++count;
  }
  return std::string{text};
}

std::size_t width_of(std::string_view text) {
  return pi::utf8::display_width(text);
}

std::string crop_to_width(std::string_view text, std::size_t max_width) {
  if (max_width == 0) {
    return {};
  }
  std::size_t width = 0;
  std::size_t offset = 0;
  while (offset < text.size()) {
    const auto decoded = pi::utf8::decode(text, offset);
    const std::size_t cell = static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    if (width + cell > max_width) {
      return std::string{text.substr(0, offset)} + "\u2026";
    }
    width += cell;
    offset += decoded.length;
  }
  return std::string{text};
}

std::string trim_fraction(std::string text) {
  const std::size_t dot = text.find('.');
  if (dot == std::string::npos) {
    return text;
  }
  std::size_t end = dot + 1;
  while (end < text.size() && std::isdigit(static_cast<unsigned char>(text[end])) != 0) {
    ++end;
  }
  std::size_t trimmed = end;
  while (trimmed > dot + 1 && text[trimmed - 1] == '0') {
    --trimmed;
  }
  if (trimmed == dot + 1) {
    text.erase(dot, end - dot);
  } else {
    text.erase(trimmed, end - trimmed);
  }
  return text;
}

std::string percent_text(std::int64_t tokens, std::int64_t window) {
  if (window <= 0) {
    return "0.0";
  }
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.1f",
                static_cast<double>(tokens) * 100.0 / static_cast<double>(window));
  return buffer;
}

} // namespace

std::string format_short_count(std::int64_t value) {
  const bool negative = value < 0;
  const double abs_value = std::fabs(static_cast<double>(value));
  char buffer[32];
  if (abs_value >= 1'000'000'000.0) {
    std::snprintf(buffer, sizeof(buffer), "%.1fB", abs_value / 1'000'000'000.0);
  } else if (abs_value >= 1'000'000.0) {
    std::snprintf(buffer, sizeof(buffer), "%.1fM", abs_value / 1'000'000.0);
  } else if (abs_value >= 1'000.0) {
    std::snprintf(buffer, sizeof(buffer), "%.1fk", abs_value / 1'000.0);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(std::llround(abs_value)));
  }
  std::string text = trim_fraction(buffer);
  return negative ? "-" + text : text;
}

std::string format_status_line(const StatusInfo& info, std::size_t width) {
  std::string left = "\u2191" + format_short_count(info.input_tokens) + " \u2193" +
                     format_short_count(info.output_tokens);
  if (info.cache_read_tokens > 0) {
    left += " R" + format_short_count(info.cache_read_tokens);
  }
  if (info.cache_write_tokens > 0) {
    left += " W" + format_short_count(info.cache_write_tokens);
  }
  if (info.cache_hit_percent >= 0.0) {
    char hit[32];
    std::snprintf(hit, sizeof(hit), " CH%.1f%%", info.cache_hit_percent);
    left += hit;
  }
  char cost[32];
  std::snprintf(cost, sizeof(cost), " $%.3f", info.cost);
  left += cost;
  left += " " + percent_text(info.context_tokens, info.context_window) + "%/" +
          format_short_count(info.context_window);
  if (info.auto_compaction) {
    left += " (auto)";
  }
  if (info.queued_count > 0) {
    left += " \u21b3" + std::to_string(info.queued_count);
  }

  std::string right;
  if (!info.provider.empty()) {
    right = "(" + info.provider + ") ";
  }
  right += info.model;
  if (!info.thinking.empty()) {
    right += " \u2022 " + info.thinking;
  }
  if (!info.sandbox.empty()) {
    right += " \u2022 " + info.sandbox;
  }

  const std::size_t left_width = width_of(left);
  const std::size_t right_width = width_of(right);
  if (width == 0) {
    return left + "  " + right;
  }
  if (left_width + right_width + 1 <= width) {
    return left + std::string(width - left_width - right_width, ' ') + right;
  }
  if (right_width + 12 < width) {
    return crop_to_width(left, width - right_width - 1) + " " + right;
  }
  return crop_to_width(left, width);
}

std::string format_tool_header(std::string_view name, const provider::Json& args) {
  const auto text = [&](const char* key) -> std::string {
    if (!args.is_object()) {
      return {};
    }
    const auto it = args.find(key);
    return it != args.end() && it->is_string() ? it->get<std::string>() : std::string{};
  };

  if (name == "bash") {
    return "$ " + text("command");
  }
  if (name == "read") {
    std::string out = "read " + text("path");
    const auto offset = args.find("offset");
    const auto limit = args.find("limit");
    const bool has_offset = offset != args.end() && offset->is_number();
    const bool has_limit = limit != args.end() && limit->is_number();
    if (has_offset || has_limit) {
      out += " (";
      if (has_offset) {
        out += "offset=" + std::to_string(offset->get<std::int64_t>());
      }
      if (has_limit) {
        if (has_offset) {
          out += ", ";
        }
        out += "limit=" + std::to_string(limit->get<std::int64_t>());
      }
      out += ")";
    }
    return out;
  }
  if (name == "write" || name == "edit") {
    return std::string{name} + " " + text("path");
  }
  if (name == "grep") {
    std::string out = "grep " + text("pattern");
    const std::string path = text("path");
    if (!path.empty() && path != ".") {
      out += " in " + path;
    }
    return out;
  }
  if (name == "find") {
    return "find " + text("pattern");
  }
  if (name == "ls") {
    return "ls " + text("path");
  }
  if (args.is_object() && !args.empty()) {
    return std::string{name} + " " + args.dump();
  }
  return std::string{name};
}

std::string format_duration(double seconds) {
  if (seconds < 0.0) {
    seconds = 0.0;
  }
  char buffer[32];
  if (seconds >= 60.0) {
    const int minutes = static_cast<int>(seconds / 60.0);
    const int rest = static_cast<int>(std::fmod(seconds, 60.0));
    std::snprintf(buffer, sizeof(buffer), "%dm%02ds", minutes, rest);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%.1fs", seconds);
  }
  return buffer;
}

std::vector<std::string> format_diff_preview(std::string_view diff, std::size_t max_lines) {
  std::vector<std::string> lines;
  if (diff.empty() || max_lines == 0) {
    return lines;
  }
  std::size_t start = 0;
  std::size_t skipped = 0;
  while (start < diff.size()) {
    const std::size_t newline = diff.find('\n', start);
    const std::string_view line = newline == std::string_view::npos
                                      ? diff.substr(start)
                                      : diff.substr(start, newline - start);
    start = newline == std::string_view::npos ? diff.size() : newline + 1;
    if (line.starts_with("--- ") || line.starts_with("+++ ")) {
      continue;
    }
    if (lines.size() >= max_lines) {
      ++skipped;
      continue;
    }
    std::string text{line};
    if (!text.empty() && text.back() == '\r') {
      text.pop_back();
    }
    lines.push_back(std::move(text));
  }
  if (skipped > 0) {
    lines.push_back("\u2026 (" + std::to_string(skipped) + " more diff lines)");
  }
  return lines;
}

std::string format_output_preview(std::string_view text, std::size_t max_lines,
                                  std::size_t max_columns) {
  std::string out;
  std::size_t start = 0;
  std::size_t lines = 0;
  while (start <= text.size() && lines < max_lines) {
    const std::size_t end = text.find('\n', start);
    const std::size_t stop = end == std::string_view::npos ? text.size() : end;
    std::string line = clip_codepoints(one_line(text.substr(start, stop - start)), max_columns);
    if (!line.empty()) {
      if (!out.empty()) {
        out.push_back('\n');
      }
      out += line;
      ++lines;
    }
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  if (out.empty()) {
    return "(no output)";
  }
  if (lines >= max_lines && start < text.size()) {
    const std::string_view rest = text.substr(start);
    const bool has_content =
        std::any_of(rest.begin(), rest.end(), [](char c) { return c != '\n' && c != '\r'; });
    if (has_content) {
      out += "\n\u2026";
    }
  }
  return out;
}

std::vector<std::string> format_indented_lines(std::string_view text) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start < text.size()) {
    const std::size_t end = text.find('\n', start);
    const std::size_t stop = end == std::string_view::npos ? text.size() : end;
    out.push_back(" " + std::string{text.substr(start, stop - start)});
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  if (out.empty()) {
    out.push_back(" ");
  }
  return out;
}

} // namespace pi::tui
