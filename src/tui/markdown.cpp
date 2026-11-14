#include "tui/markdown.hpp"

#include "util/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

namespace pi::tui {

namespace {

constexpr std::string_view kReset = "\x1b[0m";
constexpr std::string_view kBold = "\x1b[1m";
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

bool looks_like_table_row(std::string_view line) {
  const std::string trimmed = trim_copy(line);
  return !trimmed.empty() && trimmed.find('|') != std::string::npos;
}

std::vector<std::string> split_table_row(std::string_view line) {
  std::string text = trim_copy(line);
  if (!text.empty() && text.front() == '|') {
    text.erase(text.begin());
  }
  if (!text.empty() && text.back() == '|') {
    text.pop_back();
  }
  std::vector<std::string> cells;
  std::string current;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == '|') {
      current.push_back('|');
      ++i;
    } else if (text[i] == '|') {
      cells.push_back(trim_copy(current));
      current.clear();
    } else {
      current.push_back(text[i]);
    }
  }
  cells.push_back(trim_copy(current));
  return cells;
}

enum class Alignment { Left, Center, Right };

Alignment cell_alignment(std::string_view cell) {
  const std::string value = trim_copy(cell);
  const bool left = !value.empty() && value.front() == ':';
  const bool right = !value.empty() && value.back() == ':';
  if (left && right) {
    return Alignment::Center;
  }
  if (right) {
    return Alignment::Right;
  }
  return Alignment::Left;
}

bool is_delimiter_row(std::string_view line) {
  const auto cells = split_table_row(line);
  if (cells.size() < 2) {
    return false;
  }
  for (const auto& cell : cells) {
    std::string value = trim_copy(cell);
    if (!value.empty() && value.front() == ':') {
      value.erase(value.begin());
    }
    if (!value.empty() && value.back() == ':') {
      value.pop_back();
    }
    if (value.size() < 3 ||
        !std::all_of(value.begin(), value.end(), [](char c) { return c == '-'; })) {
      return false;
    }
  }
  return true;
}

std::size_t display_width(std::string_view text) {
  return pi::utf8::display_width(text);
}

std::string pad_to(std::string text, std::size_t width, Alignment align) {
  const std::size_t current = display_width(text);
  if (current >= width) {
    return text;
  }
  const std::size_t missing = width - current;
  if (align == Alignment::Right) {
    return std::string(missing, ' ') + text;
  }
  if (align == Alignment::Center) {
    const std::size_t left = missing / 2;
    return std::string(left, ' ') + text + std::string(missing - left, ' ');
  }
  return text + std::string(missing, ' ');
}

std::vector<std::string> wrap_cell(std::string_view text, std::size_t width) {
  std::vector<std::string> out;
  if (width == 0) {
    return {std::string{text}};
  }
  std::string current;
  std::size_t current_width = 0;
  std::size_t offset = 0;
  while (offset < text.size()) {
    const auto decoded = pi::utf8::decode(text, offset);
    const std::size_t cell = static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    if (current_width + cell > width && !current.empty()) {
      out.push_back(std::move(current));
      current.clear();
      current_width = 0;
    }
    current.append(text.substr(offset, decoded.length));
    current_width += cell;
    offset += decoded.length;
  }
  if (!current.empty() || out.empty()) {
    out.push_back(std::move(current));
  }
  return out;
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
    return paint(line, theme_.dim);
  }
  if (slash_comment && trimmed.rfind("//", 0) == 0) {
    return paint(line, theme_.dim);
  }

  std::string out;
  std::size_t i = 0;
  while (i < line.size()) {
    if (slash_comment && i + 1 < line.size() && line[i] == '/' && line[i + 1] == '/') {
      out += paint(line.substr(i), theme_.dim);
      break;
    }
    if (hash_comment && line[i] == '#') {
      out += paint(line.substr(i), theme_.dim);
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
      out += paint(line.substr(i, end - i), theme_.success);
      i = end;
      continue;
    }
    if (std::isdigit(static_cast<unsigned char>(line[i])) != 0) {
      std::size_t end = i + 1;
      while (end < line.size() && (std::isalnum(static_cast<unsigned char>(line[end])) != 0 ||
                                   line[end] == '.' || line[end] == '\'')) {
        ++end;
      }
      out += paint(line.substr(i, end - i), theme_.warning);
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
        out += paint(word, std::string{kBold} + theme_.accent);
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
        out += paint(text.substr(i + 1, end - i - 1), theme_.accent);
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
          out += paint(text.substr(i + 1, mid - i - 1), theme_.accent);
          out += paint(" (" + std::string{text.substr(mid + 2, end - mid - 2)} + ")", theme_.dim);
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
    return " " + paint(trimmed, theme_.dim) + "\n";
  }
  if (in_code_) {
    return "  " + highlight_code(line) + "\n";
  }

  std::size_t hashes = 0;
  while (hashes < trimmed.size() && trimmed[hashes] == '#') {
    ++hashes;
  }
  if (hashes > 0 && hashes <= 6 && hashes < trimmed.size() && trimmed[hashes] == ' ') {
    const std::string code =
        (theme_.bold_headings ? std::string{kBold} : std::string{}) + theme_.accent;
    return " " + paint(trim_left(trimmed.substr(hashes + 1)), code) + "\n";
  }

  if (trimmed.rfind(">", 0) == 0) {
    return " " + paint(trimmed, theme_.dim) + "\n";
  }
  if (trimmed.size() >= 3 &&
      (all_of_char(trimmed, '-') || all_of_char(trimmed, '*') || all_of_char(trimmed, '_'))) {
    std::string rule;
    for (int i = 0; i < 24; ++i) {
      rule += "\u2500";
    }
    return " " + paint(rule, theme_.dim) + "\n";
  }

  const std::size_t indent = leading_spaces(line);
  std::string prefix(1 + indent, ' ');
  if (trimmed.size() >= 2 && (trimmed[0] == '-' || trimmed[0] == '*' || trimmed[0] == '+') &&
      trimmed[1] == ' ') {
    return prefix + paint(std::string(1, trimmed[0]), theme_.accent) + " " +
           render_inline(trimmed.substr(2)) + "\n";
  }
  std::size_t digits = 0;
  while (digits < trimmed.size() &&
         std::isdigit(static_cast<unsigned char>(trimmed[digits])) != 0) {
    ++digits;
  }
  if (digits > 0 && digits + 1 < trimmed.size() && trimmed[digits] == '.' &&
      trimmed[digits + 1] == ' ') {
    return prefix + paint(trimmed.substr(0, digits + 1), theme_.accent) + " " +
           render_inline(trimmed.substr(digits + 2)) + "\n";
  }

  return prefix + render_inline(line) + "\n";
}

std::string MarkdownRenderer::render_table() const {
  if (table_rows_.size() < 2) {
    return {};
  }
  std::vector<std::vector<std::string>> rows;
  for (std::size_t i = 0; i < table_rows_.size(); ++i) {
    if (i == 1) {
      continue; // delimiter row
    }
    rows.push_back(split_table_row(table_rows_[i]));
  }
  if (rows.empty()) {
    return {};
  }
  const auto delimiter = split_table_row(table_rows_[1]);
  const std::size_t columns = std::max<std::size_t>({rows.front().size(), delimiter.size(), 1});
  for (auto& row : rows) {
    row.resize(columns);
  }
  std::vector<Alignment> alignments(columns, Alignment::Left);
  for (std::size_t i = 0; i < columns && i < delimiter.size(); ++i) {
    alignments[i] = cell_alignment(delimiter[i]);
  }

  std::vector<std::size_t> widths(columns, 1);
  for (const auto& row : rows) {
    for (std::size_t i = 0; i < columns; ++i) {
      widths[i] = std::max(widths[i], std::min<std::size_t>(display_width(row[i]), 40));
    }
  }
  const std::size_t limit = std::max<std::size_t>(max_width_, 20);
  const auto total_width = [&]() {
    std::size_t total = 0;
    for (std::size_t width : widths) {
      total += width;
    }
    total += (columns > 0 ? (columns - 1) * 3 : 0);
    return total;
  };
  while (total_width() > limit) {
    std::size_t widest = 0;
    for (std::size_t i = 1; i < columns; ++i) {
      if (widths[i] > widths[widest]) {
        widest = i;
      }
    }
    if (widths[widest] <= 4) {
      break;
    }
    --widths[widest];
  }

  const auto render_row = [&](const std::vector<std::string>& row, bool header, std::string& out) {
    std::vector<std::vector<std::string>> wrapped(columns);
    std::size_t height = 1;
    for (std::size_t i = 0; i < columns; ++i) {
      wrapped[i] = wrap_cell(row[i], widths[i]);
      height = std::max(height, wrapped[i].size());
    }
    for (std::size_t line = 0; line < height; ++line) {
      std::string text = " ";
      for (std::size_t i = 0; i < columns; ++i) {
        if (i > 0) {
          text += " \u2502 ";
        }
        const std::string cell = line < wrapped[i].size() ? wrapped[i][line] : std::string{};
        text += pad_to(cell, widths[i], alignments[i]);
      }
      text += "\n";
      out += header ? paint(text, std::string{kBold} + theme_.accent) : text;
    }
  };

  std::string out;
  render_row(rows.front(), true, out);
  std::string separator;
  separator = " ";
  for (std::size_t i = 0; i < columns; ++i) {
    if (i > 0) {
      separator += "\u2500\u253c\u2500";
    }
    for (std::size_t n = 0; n < widths[i]; ++n) {
      separator += "\u2500";
    }
  }
  out += paint(separator + "\n", theme_.dim);
  for (std::size_t i = 1; i < rows.size(); ++i) {
    render_row(rows[i], false, out);
  }
  return out;
}

std::string MarkdownRenderer::flush_table() {
  std::string out;
  if (!table_header_.empty()) {
    out += render_line(table_header_);
    table_header_.clear();
  }
  if (in_table_) {
    out += render_table();
    table_rows_.clear();
    in_table_ = false;
  }
  return out;
}

void MarkdownRenderer::process_line(std::string_view line, std::string& out) {
  if (in_code_) {
    out += render_line(line);
    return;
  }
  if (in_table_) {
    if (trim_copy(line).empty() || !looks_like_table_row(line)) {
      out += render_table();
      table_rows_.clear();
      in_table_ = false;
    } else {
      table_rows_.push_back(std::string{line});
      return;
    }
  }
  if (!table_header_.empty()) {
    if (is_delimiter_row(line)) {
      table_rows_.clear();
      table_rows_.push_back(table_header_);
      table_rows_.push_back(std::string{line});
      table_header_.clear();
      in_table_ = true;
      return;
    }
    out += render_line(table_header_);
    table_header_.clear();
  }
  if (looks_like_table_row(line)) {
    table_header_ = std::string{line};
    return;
  }
  out += render_line(line);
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
      out += flush_table();
      if (!in_code_) {
        code_language_ = std::string{trim_left(trimmed.substr(3))};
      } else {
        code_language_.clear();
      }
      in_code_ = !in_code_;
      out += render_line(line);
    } else {
      process_line(line, out);
    }
    start = newline + 1;
  }
  if (start > 0) {
    pending_.erase(0, start);
  }
  return out;
}

std::string MarkdownRenderer::flush() {
  std::string out = flush_table();
  if (!pending_.empty()) {
    out += render_line(pending_);
    pending_.clear();
  }
  return out;
}

void MarkdownRenderer::reset() {
  pending_.clear();
  in_code_ = false;
  code_language_.clear();
  table_header_.clear();
  table_rows_.clear();
  in_table_ = false;
}

} // namespace pi::tui
