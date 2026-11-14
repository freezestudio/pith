#include "tool/glob.hpp"

#include <cstddef>
#include <vector>

namespace pi::tool {

namespace {

void append_escaped(char c, std::string& out) {
  switch (c) {
  case '.':
  case '^':
  case '$':
  case '+':
  case '(':
  case ')':
  case '|':
  case '{':
  case '}':
  case '[':
  case ']':
  case '*':
  case '?':
  case '\\':
    out.push_back('\\');
    out.push_back(c);
    break;
  default:
    out.push_back(c);
    break;
  }
}

// 找到与 pattern[open] 处 '{' 配对的 '}'；返回 npos 表示不配对。
std::size_t find_closing_brace(std::string_view pattern, std::size_t open) {
  int depth = 0;
  for (std::size_t i = open; i < pattern.size(); ++i) {
    if (pattern[i] == '\\' && i + 1 < pattern.size()) {
      ++i;
      continue;
    }
    if (pattern[i] == '{') {
      ++depth;
    } else if (pattern[i] == '}') {
      --depth;
      if (depth == 0) {
        return i;
      }
    }
  }
  return std::string_view::npos;
}

void split_alternatives(std::string_view body, std::vector<std::string_view>& out) {
  std::size_t start = 0;
  int depth = 0;
  for (std::size_t i = 0; i < body.size(); ++i) {
    if (body[i] == '\\' && i + 1 < body.size()) {
      ++i;
      continue;
    }
    if (body[i] == '{') {
      ++depth;
    } else if (body[i] == '}') {
      if (depth > 0) {
        --depth;
      }
    } else if (body[i] == ',' && depth == 0) {
      out.push_back(body.substr(start, i - start));
      start = i + 1;
    }
  }
  out.push_back(body.substr(start));
}

void translate(std::string_view pattern, std::string& out) {
  for (std::size_t i = 0; i < pattern.size(); ++i) {
    const char c = pattern[i];
    switch (c) {
    case '\\':
      if (i + 1 < pattern.size()) {
        append_escaped(pattern[++i], out);
      } else {
        out += "\\\\";
      }
      break;
    case '*': {
      bool double_star = false;
      while (i + 1 < pattern.size() && pattern[i + 1] == '*') {
        double_star = true;
        ++i;
      }
      if (double_star) {
        // `**/` 允许零层目录，`a/**/b` 也能匹配 `a/b`。
        if (i + 1 < pattern.size() && pattern[i + 1] == '/') {
          out += "(?:.*/)?";
          ++i;
        } else {
          out += ".*";
        }
      } else {
        out += "[^/]*";
      }
      break;
    }
    case '?':
      out += "[^/]";
      break;
    case '[': {
      // 字符类：支持 [!abc] / [^abc]，允许 ']' 作为首字符。
      std::size_t j = i + 1;
      bool negated = false;
      if (j < pattern.size() && (pattern[j] == '!' || pattern[j] == '^')) {
        negated = true;
        ++j;
      }
      std::size_t class_start = j;
      if (j < pattern.size() && pattern[j] == ']') {
        ++j;
      }
      while (j < pattern.size() && pattern[j] != ']') {
        ++j;
      }
      if (j >= pattern.size()) {
        append_escaped('[', out);
        break;
      }
      out.push_back('[');
      if (negated) {
        out.push_back('^');
      }
      for (std::size_t k = class_start; k < j; ++k) {
        if (pattern[k] == '\\' && k + 1 < j) {
          ++k;
        }
        if (pattern[k] == '\\' || pattern[k] == '[' || pattern[k] == '^') {
          out.push_back('\\');
        }
        out.push_back(pattern[k]);
      }
      out.push_back(']');
      i = j;
      break;
    }
    case '{': {
      const std::size_t close = find_closing_brace(pattern, i);
      if (close == std::string_view::npos) {
        append_escaped('{', out);
        break;
      }
      const std::string_view body = pattern.substr(i + 1, close - i - 1);
      std::vector<std::string_view> parts;
      split_alternatives(body, parts);
      if (parts.size() < 2) {
        // `{a}` 按字面量处理。
        append_escaped('{', out);
        translate(body, out);
        append_escaped('}', out);
      } else {
        out += "(?:";
        for (std::size_t p = 0; p < parts.size(); ++p) {
          if (p != 0) {
            out.push_back('|');
          }
          translate(parts[p], out);
        }
        out.push_back(')');
      }
      i = close;
      break;
    }
    default:
      append_escaped(c, out);
      break;
    }
  }
}

} // namespace

Glob::Glob(std::string_view pattern) : source_(pattern) {
  std::string body;
  body.reserve(pattern.size() * 2 + 8);
  translate(pattern, body);
  try {
    regex_ = std::regex("^" + body + "$", std::regex::ECMAScript | std::regex::optimize);
    valid_ = true;
  } catch (const std::regex_error&) {
    valid_ = false;
  }
}

bool Glob::matches(std::string_view text) const {
  if (!valid_) {
    return source_ == text;
  }
  try {
    return std::regex_match(text.begin(), text.end(), regex_);
  } catch (const std::regex_error&) {
    return false;
  }
}

bool glob_match(std::string_view pattern, std::string_view text) {
  return Glob{pattern}.matches(text);
}

} // namespace pi::tool
