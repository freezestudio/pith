#include "tui/search.hpp"

#include "util/utf8.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

namespace {

bool is_escape_final(unsigned char c) {
  return c >= 0x40 && c <= 0x7E;
}

std::string ascii_lower(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string clip_preview(std::string_view text, std::size_t max_columns) {
  std::string out;
  std::size_t columns = 0;
  std::size_t index = 0;
  while (index < text.size()) {
    const pi::utf8::Decoded decoded = pi::utf8::decode(text, index);
    if (decoded.length == 0) {
      break;
    }
    const std::size_t width =
        static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    if (columns + width > max_columns) {
      out += "\u2026";
      break;
    }
    out.append(text.substr(index, decoded.length));
    columns += width;
    index += decoded.length;
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '\t' || out.back() == '\r')) {
    out.pop_back();
  }
  return out;
}

} // namespace

std::string strip_ansi(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  std::size_t i = 0;
  while (i < text.size()) {
    if (static_cast<unsigned char>(text[i]) != 0x1B) {
      out.push_back(text[i]);
      ++i;
      continue;
    }
    ++i;
    if (i >= text.size()) {
      break;
    }
    if (text[i] == '[') {
      ++i;
      while (i < text.size() && !is_escape_final(static_cast<unsigned char>(text[i]))) {
        ++i;
      }
      if (i < text.size()) {
        ++i;
      }
      continue;
    }
    if (text[i] == ']') {
      ++i;
      while (i < text.size()) {
        if (text[i] == '\a') {
          ++i;
          break;
        }
        if (text[i] == 0x1B && i + 1 < text.size() && text[i + 1] == '\\') {
          i += 2;
          break;
        }
        ++i;
      }
      continue;
    }
    // 其他两字节转义：ESC + 一个字符。
    ++i;
  }
  return out;
}

std::vector<SearchMatch> search_transcript(const std::vector<std::string>& lines,
                                           std::string_view query, std::size_t max_matches) {
  std::vector<SearchMatch> matches;
  std::string needle{query};
  while (!needle.empty() && (needle.front() == ' ' || needle.front() == '\t')) {
    needle.erase(needle.begin());
  }
  while (!needle.empty() && (needle.back() == ' ' || needle.back() == '\t')) {
    needle.pop_back();
  }
  if (needle.empty() || max_matches == 0) {
    return matches;
  }
  const std::string lower_needle = ascii_lower(needle);

  for (std::size_t row = 0; row < lines.size() && matches.size() < max_matches; ++row) {
    const std::string plain = strip_ansi(lines[row]);
    const std::string lower = ascii_lower(plain);
    std::size_t position = 0;
    while (matches.size() < max_matches) {
      const std::size_t found = lower.find(lower_needle, position);
      if (found == std::string::npos) {
        break;
      }
      SearchMatch match;
      match.line = row;
      match.start_col = pi::utf8::display_width(std::string_view{plain}.substr(0, found));
      match.end_col = match.start_col +
                      pi::utf8::display_width(std::string_view{plain}.substr(found, needle.size()));
      match.preview = clip_preview(plain, 120);
      matches.push_back(std::move(match));
      position = found + std::max<std::size_t>(1, needle.size());
    }
  }
  return matches;
}

std::string highlight_ansi_span(std::string_view line, std::size_t start_col, std::size_t end_col,
                                std::string_view open, std::string_view close) {
  if (end_col <= start_col || open.empty()) {
    return std::string{line};
  }
  std::string out;
  out.reserve(line.size() + open.size() + close.size());
  std::size_t column = 0;
  bool opened = false;
  bool closed = false;
  std::size_t i = 0;
  while (i < line.size()) {
    if (static_cast<unsigned char>(line[i]) == 0x1B) {
      const std::size_t start = i;
      ++i;
      if (i < line.size() && line[i] == '[') {
        ++i;
        while (i < line.size() && !is_escape_final(static_cast<unsigned char>(line[i]))) {
          ++i;
        }
        if (i < line.size()) {
          ++i;
        }
      } else if (i < line.size() && line[i] == ']') {
        ++i;
        while (i < line.size()) {
          if (line[i] == '\a') {
            ++i;
            break;
          }
          if (line[i] == 0x1B && i + 1 < line.size() && line[i + 1] == '\\') {
            i += 2;
            break;
          }
          ++i;
        }
      } else if (i < line.size()) {
        ++i;
      }
      out.append(line.substr(start, i - start));
      continue;
    }

    const pi::utf8::Decoded decoded = pi::utf8::decode(line, i);
    const std::size_t length = decoded.length == 0 ? 1 : decoded.length;
    const std::size_t width =
        static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    if (!opened && column >= start_col) {
      out.append(open);
      opened = true;
    }
    out.append(line.substr(i, length));
    column += width;
    if (opened && !closed && column >= end_col) {
      out.append(close);
      closed = true;
    }
    i += length;
  }
  if (!opened) {
    out.append(open);
  }
  if (!closed) {
    out.append(close);
  }
  return out;
}

} // namespace pi::tui
