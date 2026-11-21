#include "tui/format.hpp"

#include "base/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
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

// 跳过 CSI/ESC 序列，返回序列字节数（至少 1）。
std::size_t ansi_sequence_length(std::string_view text, std::size_t offset) {
  if (offset + 1 >= text.size()) {
    return 1;
  }
  if (text[offset + 1] != '[') {
    return 2;
  }
  std::size_t i = offset + 2;
  while (i < text.size() && !(text[i] >= '@' && text[i] <= '~')) {
    ++i;
  }
  return i < text.size() ? i - offset + 1 : text.size() - offset;
}

std::size_t width_of(std::string_view text) {
  std::size_t width = 0;
  std::size_t offset = 0;
  while (offset < text.size()) {
    if (text[offset] == '\x1b') {
      offset += ansi_sequence_length(text, offset);
      continue;
    }
    const auto decoded = pi::utf8::decode(text, offset);
    width += static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    offset += decoded.length;
  }
  return width;
}

std::string crop_to_width(std::string_view text, std::size_t max_width) {
  if (max_width == 0) {
    return {};
  }
  std::string out;
  std::size_t width = 0;
  std::size_t offset = 0;
  while (offset < text.size()) {
    if (text[offset] == '\x1b') {
      const std::size_t length = ansi_sequence_length(text, offset);
      out.append(text.substr(offset, length));
      offset += length;
      continue;
    }
    const auto decoded = pi::utf8::decode(text, offset);
    const std::size_t cell = static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    if (width + cell > max_width) {
      out += "\u2026";
      if (out.find('\x1b') != std::string::npos) {
        out += "\x1b[0m";
      }
      return out;
    }
    out.append(text.substr(offset, decoded.length));
    width += cell;
    offset += decoded.length;
  }
  return out;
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

double percent_value(std::int64_t tokens, std::int64_t window) {
  if (window <= 0) {
    return 0.0;
  }
  return static_cast<double>(tokens) * 100.0 / static_cast<double>(window);
}

std::string percent_text(std::int64_t tokens, std::int64_t window) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.1f", percent_value(tokens, window));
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

std::string format_status_line(const StatusInfo& info, std::size_t width,
                               std::string_view warning_color,
                               std::string_view error_color) {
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
  const double context_percent = percent_value(info.context_tokens, info.context_window);
  std::string context = percent_text(info.context_tokens, info.context_window) + "%/" +
                        format_short_count(info.context_window);
  if (context_percent >= 75.0 && !error_color.empty()) {
    context = std::string{error_color} + context + "\x1b[0m";
  } else if (context_percent >= 50.0 && !warning_color.empty()) {
    context = std::string{warning_color} + context + "\x1b[0m";
  }
  left += " " + context;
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
  if (!info.git_branch.empty()) {
    right += " \u2022 " + info.git_branch;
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

namespace {

std::string read_git_head(const std::filesystem::path& head) {
  std::ifstream in(head);
  if (!in) {
    return {};
  }
  std::string line;
  std::getline(in, line);
  if (line.starts_with("ref: ")) {
    std::string ref = line.substr(5);
    constexpr std::string_view kHeads = "refs/heads/";
    if (ref.starts_with(kHeads)) {
      ref.erase(0, kHeads.size());
    }
    return ref;
  }
  // detached HEAD：显示 7 位短 hash。
  if (line.size() >= 7 &&
      std::all_of(line.begin(), line.begin() + 7, [](unsigned char c) {
        return std::isxdigit(c) != 0;
      })) {
    return line.substr(0, 7);
  }
  return {};
}

} // namespace

std::string detect_git_branch(const std::filesystem::path& cwd) {
  std::error_code ec;
  std::filesystem::path dir = cwd.empty() ? std::filesystem::current_path(ec) : cwd;
  if (ec || dir.empty()) {
    return {};
  }
  for (;;) {
    const auto dotgit = dir / ".git";
    if (std::filesystem::is_directory(dotgit, ec) && !ec) {
      return read_git_head(dotgit / "HEAD");
    }
    if (std::filesystem::is_regular_file(dotgit, ec) && !ec) {
      // worktree / submodule：.git 文件内容为 "gitdir: <path>"。
      std::ifstream in(dotgit);
      std::string line;
      if (std::getline(in, line) && line.starts_with("gitdir: ")) {
        std::filesystem::path gitdir = line.substr(8);
        if (gitdir.is_relative()) {
          gitdir = dir / gitdir;
        }
        return read_git_head(gitdir / "HEAD");
      }
      return {};
    }
    const auto parent = dir.parent_path();
    if (parent.empty() || parent == dir) {
      return {};
    }
    dir = parent;
  }
}

} // namespace pi::tui
