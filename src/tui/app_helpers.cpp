#include "tui/app_helpers.hpp"

#include "base/utf8.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <ctime>
#include <string>
#include <string_view>

namespace pi::tui::detail {

// 按码点裁剪，避免切断 UTF-8。
std::string clip(std::string_view text, std::size_t max_chars) {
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

std::string clip_display(std::string_view text, std::size_t max_width) {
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

std::string crop_ansi(std::string_view text, std::size_t max_width) {
  std::string out;
  std::size_t width = 0;
  std::size_t i = 0;
  while (i < text.size()) {
    if (text[i] == '\x1b' && i + 1 < text.size() && text[i + 1] == '[') {
      std::size_t j = i + 2;
      while (j < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[j]);
        if (c >= 0x40 && c <= 0x7E) {
          ++j;
          break;
        }
        ++j;
      }
      out.append(text.substr(i, j - i));
      i = j;
      continue;
    }
    const auto decoded = pi::utf8::decode(text, i);
    const std::size_t cell = static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    if (width + cell > max_width) {
      out += "\x1b[0m";
      break;
    }
    out.append(text.substr(i, decoded.length));
    width += cell;
    i += decoded.length;
  }
  return out;
}

std::string one_line(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    out.push_back(c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
  }
  return out;
}

// 按可见列截取文本（[start_col, end_col)）；跨列字符整体保留。
std::string slice_columns(std::string_view text, std::size_t start_col, std::size_t end_col) {
  std::string out;
  std::size_t offset = 0;
  std::size_t column = 0;
  while (offset < text.size()) {
    const auto decoded = pi::utf8::decode(text, offset);
    const std::size_t width =
        static_cast<std::size_t>(std::max(0, pi::utf8::codepoint_width(decoded.codepoint)));
    const std::size_t next = column + width;
    if (next > start_col && column < end_col) {
      out.append(text.substr(offset, decoded.length));
    }
    column = next;
    offset += decoded.length;
  }
  return out;
}

std::string shell_quote(std::string_view text) {
  std::string out{"'"};
  for (char c : text) {
    if (c == '\'') {
      out += "'\\''";
    } else {
      out.push_back(c);
    }
  }
  out.push_back('\'');
  return out;
}

std::string local_timestamp() {
  // std::chrono::current_zone() 在部分 libc++（macOS）尚未提供，用 POSIX 本地时间。
  const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm local{};
#if defined(_WIN32)
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  char buffer[32] = {};
  const std::size_t size = std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &local);
  return std::string(buffer, size);
}

std::string message_text(const Json& message) {
  const auto content = message.find("content");
  if (content == message.end() || !content->is_array()) {
    return {};
  }
  std::string out;
  for (const auto& block : *content) {
    if (block.is_object() && block.value("type", "") == "text") {
      out += block.value("text", "");
    }
  }
  return out;
}

std::string trim_copy(std::string_view text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) {
    ++begin;
  }
  while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) {
    --end;
  }
  return std::string{text.substr(begin, end - begin)};
}

std::string lower_copy(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

bool is_thinking_level(std::string_view level) {
  return level == "off" || level == "minimal" || level == "low" || level == "medium" ||
         level == "high" || level == "xhigh" || level == "max";
}

std::string provider_effort(std::string_view level) {
  if (level == "minimal" || level == "low") {
    return "low";
  }
  if (level == "xhigh" || level == "max") {
    return "max";
  }
  return std::string{level};
}

} // namespace pi::tui::detail
