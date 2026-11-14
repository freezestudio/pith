#include "tui/markdown.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <unordered_set>

namespace pi::tui {

namespace {

constexpr std::string_view kReset = "\x1b[0m";
constexpr std::string_view kBold = "\x1b[1m";
constexpr std::string_view kDim = "\x1b[2m";
constexpr std::string_view kCyan = "\x1b[36m";
constexpr std::string_view kGreen = "\x1b[32m";
constexpr std::string_view kYellow = "\x1b[33m";
constexpr std::string_view kStrike = "\x1b[9m";

bool all_of_char(std::string_view text, char c) {
  return !text.empty() && std::all_of(text.begin(), text.end(), [c](char ch) { return ch == c; });
}

std::string_view trim_left(std::string_view text) {
  std::size_t i = 0;
  while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) {
    ++i;
  }
  return text.substr(i);
}

std::size_t leading_spaces(std::string_view text) {
  std::size_t i = 0;
  while (i < text.size() && text[i] == ' ') {
    ++i;
  }
  return i;
}

bool ident_start(char c) {
  return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool ident_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool is_keyword(std::string_view word) {
  static const std::unordered_set<std::string_view> keywords = {
      "auto",      "bool",       "break",     "case",     "catch",     "class",    "const",
      "constexpr", "continue",   "default",   "delete",   "do",        "double",   "else",
      "enum",      "explicit",   "extern",    "false",    "float",     "for",      "friend",
      "if",        "inline",     "int",       "long",     "namespace", "new",      "nullptr",
      "operator",  "private",    "protected", "public",   "return",    "short",    "signed",
      "sizeof",    "static",     "struct",    "switch",   "template",  "this",     "throw",
      "true",      "try",        "typedef",   "typename", "union",     "unsigned", "using",
      "virtual",   "void",       "volatile",  "while",    "def",       "elif",     "except",
      "finally",   "from",       "global",    "import",   "in",        "is",       "lambda",
      "None",      "nonlocal",   "not",       "or",       "pass",      "raise",    "with",
      "yield",     "let",        "var",       "function", "async",     "await",    "export",
      "extends",   "implements", "interface", "package",  "type",      "fn",       "impl",
      "match",     "mod",        "mut",       "pub",      "ref",       "self",     "Self",
      "trait",     "where",      "break",     "echo",     "then",      "fi",       "done",
      "local",     "readonly",   "declare",   "function", "interface"};
  return keywords.contains(word);
}

bool hash_comment_language(std::string_view language) {
  return language == "py" || language == "python" || language == "sh" || language == "bash" ||
         language == "zsh" || language == "ruby" || language == "rb" || language == "yaml" ||
         language == "yml" || language == "toml";
}

bool slash_comment_language(std::string_view language) {
  return language == "c" || language == "cpp" || language == "c++" || language == "cc" ||
         language == "h" || language == "hpp" || language == "js" || language == "javascript" ||
         language == "ts" || language == "typescript" || language == "rust" || language == "rs" ||
         language == "go" || language == "java" || language == "swift" || language == "kt" ||
         language == "kotlin";
}

} // namespace

std::string MarkdownRenderer::paint(std::string_view text, std::string_view code) const {
  if (!color_ || text.empty()) {
    return std::string{text};
  }
  return std::string{code} + std::string{text} + std::string{kReset};
}

std::string MarkdownRenderer::highlight_code(std::string_view line) const {
  if (!color_) {
    return std::string{line};
  }
  const std::string_view trimmed = trim_left(line);
  const bool hash_comment = hash_comment_language(code_language_);
  const bool slash_comment = slash_comment_language(code_language_);
  if (hash_comment && trimmed.rfind("#", 0) == 0) {
    return paint(line, kDim);
  }
  if (slash_comment && trimmed.rfind("//", 0) == 0) {
    return paint(line, kDim);
  }

  std::string out;
  std::size_t i = 0;
  while (i < line.size()) {
    if (slash_comment && i + 1 < line.size() && line[i] == '/' && line[i + 1] == '/') {
      out += paint(line.substr(i), kDim);
      break;
    }
    if (hash_comment && line[i] == '#') {
      out += paint(line.substr(i), kDim);
      break;
    }
    if (line[i] == '"' || line[i] == '\'') {
      const char quote = line[i];
      std::size_t end = i + 1;
      while (end < line.size()) {
        if (line[end] == '\\' && end + 1 < line.size()) {
          end += 2;
          continue;
        }
        if (line[end] == quote) {
          ++end;
          break;
        }
        ++end;
      }
      out += paint(line.substr(i, end - i), kGreen);
      i = end;
      continue;
    }
    if (std::isdigit(static_cast<unsigned char>(line[i])) != 0) {
      std::size_t end = i + 1;
      while (end < line.size() && (std::isalnum(static_cast<unsigned char>(line[end])) != 0 ||
                                   line[end] == '.' || line[end] == '\'')) {
        ++end;
      }
      out += paint(line.substr(i, end - i), kYellow);
      i = end;
      continue;
    }
    if (ident_start(line[i])) {
      std::size_t end = i + 1;
      while (end < line.size() && ident_char(line[end])) {
        ++end;
      }
      const std::string_view word = line.substr(i, end - i);
      if (is_keyword(word)) {
        out += paint(word, std::string{kBold} + std::string{kCyan});
      } else {
        out += word;
      }
      i = end;
      continue;
    }
    out.push_back(line[i]);
    ++i;
  }
  return out;
}

std::string MarkdownRenderer::render_inline(std::string_view text) const {
  std::string out;
  std::size_t i = 0;
  while (i < text.size()) {
    if (text[i] == '`') {
      const std::size_t end = text.find('`', i + 1);
      if (end != std::string_view::npos) {
        out += paint(text.substr(i + 1, end - i - 1), kCyan);
        i = end + 1;
        continue;
      }
    }
    if (i + 1 < text.size() && text[i] == '*' && text[i + 1] == '*') {
      const std::size_t end = text.find("**", i + 2);
      if (end != std::string_view::npos) {
        out += paint(text.substr(i + 2, end - i - 2), kBold);
        i = end + 2;
        continue;
      }
    }
    if (i + 1 < text.size() && text[i] == '~' && text[i + 1] == '~') {
      const std::size_t end = text.find("~~", i + 2);
      if (end != std::string_view::npos) {
        out += paint(text.substr(i + 2, end - i - 2), kStrike);
        i = end + 2;
        continue;
      }
    }
    if (text[i] == '[') {
      const std::size_t mid = text.find("](", i + 1);
      if (mid != std::string_view::npos) {
        const std::size_t end = text.find(')', mid + 2);
        if (end != std::string_view::npos) {
          out += paint(text.substr(i + 1, mid - i - 1), kCyan);
          out += paint(" (" + std::string{text.substr(mid + 2, end - mid - 2)} + ")", kDim);
          i = end + 1;
          continue;
        }
      }
    }
    out.push_back(text[i]);
    ++i;
  }
  return out;
}

std::string MarkdownRenderer::render_line(std::string_view line) const {
  if (!line.empty() && line.back() == '\r') {
    line.remove_suffix(1);
  }
  if (line.empty()) {
    return "\n";
  }

  const std::string_view trimmed = trim_left(line);
  if (trimmed.rfind("```", 0) == 0) {
    return " " + paint(trimmed, kDim) + "\n";
  }
  if (in_code_) {
    return "  " + highlight_code(line) + "\n";
  }

  std::size_t hashes = 0;
  while (hashes < trimmed.size() && trimmed[hashes] == '#') {
    ++hashes;
  }
  if (hashes > 0 && hashes <= 6 && hashes < trimmed.size() && trimmed[hashes] == ' ') {
    return " " +
           paint(trim_left(trimmed.substr(hashes + 1)), std::string{kBold} + std::string{kCyan}) +
           "\n";
  }

  if (trimmed.rfind(">", 0) == 0) {
    return " " + paint(trimmed, kDim) + "\n";
  }
  if (trimmed.size() >= 3 &&
      (all_of_char(trimmed, '-') || all_of_char(trimmed, '*') || all_of_char(trimmed, '_'))) {
    std::string rule;
    for (int i = 0; i < 24; ++i) {
      rule += "\u2500";
    }
    return " " + paint(rule, kDim) + "\n";
  }

  const std::size_t indent = leading_spaces(line);
  std::string prefix(1 + indent, ' ');
  if (trimmed.size() >= 2 && (trimmed[0] == '-' || trimmed[0] == '*' || trimmed[0] == '+') &&
      trimmed[1] == ' ') {
    return prefix + paint(std::string(1, trimmed[0]), kCyan) + " " +
           render_inline(trimmed.substr(2)) + "\n";
  }
  std::size_t digits = 0;
  while (digits < trimmed.size() &&
         std::isdigit(static_cast<unsigned char>(trimmed[digits])) != 0) {
    ++digits;
  }
  if (digits > 0 && digits + 1 < trimmed.size() && trimmed[digits] == '.' &&
      trimmed[digits + 1] == ' ') {
    return prefix + paint(trimmed.substr(0, digits + 1), kCyan) + " " +
           render_inline(trimmed.substr(digits + 2)) + "\n";
  }

  return prefix + render_inline(line) + "\n";
}

std::string MarkdownRenderer::feed(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  pending_.append(text);
  std::string out;
  std::size_t start = 0;
  while (true) {
    const std::size_t newline = pending_.find('\n', start);
    if (newline == std::string::npos) {
      break;
    }
    const std::string_view line{pending_.data() + start, newline - start};
    const std::string_view trimmed = trim_left(line);
    if (trimmed.rfind("```", 0) == 0) {
      if (!in_code_) {
        code_language_ = std::string{trim_left(trimmed.substr(3))};
      } else {
        code_language_.clear();
      }
      in_code_ = !in_code_;
    }
    out += render_line(line);
    start = newline + 1;
  }
  if (start > 0) {
    pending_.erase(0, start);
  }
  return out;
}

std::string MarkdownRenderer::flush() {
  if (pending_.empty()) {
    return {};
  }
  const std::string out = render_line(pending_);
  pending_.clear();
  return out;
}

void MarkdownRenderer::reset() {
  pending_.clear();
  in_code_ = false;
  code_language_.clear();
}

} // namespace pi::tui
