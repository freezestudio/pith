#include "tui/markdown.hpp"

#include "base/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <functional>
#include <string>
#include <unordered_map>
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

std::string_view trim_view(std::string_view text) {
  text = trim_left(text);
  std::size_t end = text.size();
  while (end > 0 && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) {
    --end;
  }
  return text.substr(0, end);
}

std::string superscript_text(std::string_view text) {
  std::string out;
  for (char c : text) {
    switch (c) {
    case '0': out += "\u2070"; break;
    case '1': out += "\u00b9"; break;
    case '2': out += "\u00b2"; break;
    case '3': out += "\u00b3"; break;
    case '4': out += "\u2074"; break;
    case '5': out += "\u2075"; break;
    case '6': out += "\u2076"; break;
    case '7': out += "\u2077"; break;
    case '8': out += "\u2078"; break;
    case '9': out += "\u2079"; break;
    case '+': out += "\u207a"; break;
    case '-': out += "\u207b"; break;
    case '=': out += "\u207c"; break;
    case '(': out += "\u207d"; break;
    case ')': out += "\u207e"; break;
    case 'n': out += "\u207f"; break;
    case 'i': out += "\u2071"; break;
    case ' ': break;
    default: out.push_back(c); break;
    }
  }
  return out;
}

std::string subscript_text(std::string_view text) {
  std::string out;
  for (char c : text) {
    switch (c) {
    case '0': out += "\u2080"; break;
    case '1': out += "\u2081"; break;
    case '2': out += "\u2082"; break;
    case '3': out += "\u2083"; break;
    case '4': out += "\u2084"; break;
    case '5': out += "\u2085"; break;
    case '6': out += "\u2086"; break;
    case '7': out += "\u2087"; break;
    case '8': out += "\u2088"; break;
    case '9': out += "\u2089"; break;
    case '+': out += "\u208a"; break;
    case '-': out += "\u208b"; break;
    case '=': out += "\u208c"; break;
    case '(': out += "\u208d"; break;
    case ')': out += "\u208e"; break;
    case 'a': out += "\u2090"; break;
    case 'e': out += "\u2091"; break;
    case 'h': out += "\u2095"; break;
    case 'i': out += "\u1d62"; break;
    case 'j': out += "\u2c7c"; break;
    case 'k': out += "\u2096"; break;
    case 'l': out += "\u2097"; break;
    case 'm': out += "\u2098"; break;
    case 'n': out += "\u2099"; break;
    case 'o': out += "\u2092"; break;
    case 'p': out += "\u209a"; break;
    case 'r': out += "\u1d63"; break;
    case 's': out += "\u209b"; break;
    case 't': out += "\u209c"; break;
    case 'u': out += "\u1d64"; break;
    case 'v': out += "\u1d65"; break;
    case 'x': out += "\u2093"; break;
    case ' ': break;
    default: out.push_back(c); break;
    }
  }
  return out;
}

std::string read_math_group(std::string_view text, std::size_t& index) {
  if (index >= text.size()) {
    return {};
  }
  if (text[index] != '{') {
    const auto decoded = pi::utf8::decode(text, index);
    const std::string out{text.substr(index, decoded.length)};
    index += decoded.length;
    return out;
  }
  std::size_t depth = 0;
  std::size_t start = index + 1;
  std::size_t end = start;
  for (; end < text.size(); ++end) {
    if (text[end] == '{') {
      ++depth;
    } else if (text[end] == '}') {
      if (depth == 0) {
        break;
      }
      --depth;
    }
  }
  const std::string out{text.substr(start, end - start)};
  index = end < text.size() ? end + 1 : text.size();
  return out;
}

std::string math_symbol(std::string_view name) {
  if (name == "alpha") return "\u03b1";
  if (name == "beta") return "\u03b2";
  if (name == "gamma") return "\u03b3";
  if (name == "delta") return "\u03b4";
  if (name == "epsilon") return "\u03b5";
  if (name == "theta") return "\u03b8";
  if (name == "lambda") return "\u03bb";
  if (name == "mu") return "\u03bc";
  if (name == "pi") return "\u03c0";
  if (name == "rho") return "\u03c1";
  if (name == "sigma") return "\u03c3";
  if (name == "tau") return "\u03c4";
  if (name == "phi") return "\u03c6";
  if (name == "omega") return "\u03c9";
  if (name == "sum") return "\u2211";
  if (name == "prod") return "\u220f";
  if (name == "int") return "\u222b";
  if (name == "infty") return "\u221e";
  if (name == "pm") return "\u00b1";
  if (name == "times") return "\u00d7";
  if (name == "cdot") return "\u00b7";
  if (name == "le" || name == "leq") return "\u2264";
  if (name == "ge" || name == "geq") return "\u2265";
  if (name == "ne" || name == "neq") return "\u2260";
  if (name == "approx") return "\u2248";
  if (name == "to" || name == "rightarrow") return "\u2192";
  if (name == "leftarrow") return "\u2190";
  if (name == "Rightarrow") return "\u21d2";
  return {};
}

std::string render_math(std::string_view text) {
  std::string out;
  for (std::size_t i = 0; i < text.size();) {
    const char c = text[i];
    if (c == '\\') {
      ++i;
      if (i >= text.size()) {
        break;
      }
      if (text[i] == '\\' || text[i] == ',' || text[i] == ';' || text[i] == '!' ||
          text[i] == ' ') {
        out.push_back(' ');
        ++i;
        continue;
      }
      std::size_t start = i;
      while (i < text.size() && std::isalpha(static_cast<unsigned char>(text[i])) != 0) {
        ++i;
      }
      const std::string_view name = text.substr(start, i - start);
      if (name == "sqrt" || name == "text" || name == "mathrm" || name == "mathbf") {
        const std::string group = read_math_group(text, i);
        out += name == "sqrt" ? "\u221a" + group : group;
      } else if (name == "frac") {
        const std::string numerator = read_math_group(text, i);
        const std::string denominator = read_math_group(text, i);
        out += numerator + "/" + denominator;
      } else {
        const std::string symbol = math_symbol(name);
        out += symbol.empty() ? std::string{name} : symbol;
      }
      continue;
    }
    if (c == '^' || c == '_') {
      ++i;
      const std::string group = read_math_group(text, i);
      out += c == '^' ? superscript_text(group) : subscript_text(group);
      continue;
    }
    if (c == '{' || c == '}') {
      ++i;
      continue;
    }
    out.push_back(c);
    ++i;
  }
  return out;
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
    if (text[i] == '$') {
      const bool display = i + 1 < text.size() && text[i + 1] == '$';
      const std::size_t content_start = i + (display ? 2 : 1);
      const std::size_t end = text.find(display ? "$$" : "$", content_start);
      if (end != std::string_view::npos && end > content_start) {
        out += render_math(text.substr(content_start, end - content_start));
        i = end + (display ? 2 : 1);
        continue;
      }
    }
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

std::string MarkdownRenderer::render_mermaid_block(
    const std::vector<std::string>& lines) const {
  struct Node {
    std::string id;
    std::string label;
    std::vector<std::size_t> next;
  };
  std::vector<Node> nodes;
  std::unordered_map<std::string, std::size_t> index;
  std::string direction;
  std::string raw;
  for (const auto& line : lines) {
    if (!raw.empty()) {
      raw.push_back('\n');
    }
    raw += line;
  }

  const auto ensure_node = [&](std::string id, std::string label) -> std::size_t {
    if (id.empty()) {
      id = label;
    }
    const auto found = index.find(id);
    if (found != index.end()) {
      if (nodes[found->second].label.empty() || nodes[found->second].label == id) {
        nodes[found->second].label = std::move(label);
      }
      return found->second;
    }
    const std::size_t position = nodes.size();
    index.emplace(id, position);
    nodes.push_back(Node{std::move(id), std::move(label), {}});
    return position;
  };

  const auto parse_node = [](std::string_view text) {
    text = trim_view(text);
    const std::size_t open = text.find_first_of("[({");
    if (open == std::string_view::npos) {
      return std::pair<std::string, std::string>{std::string{text}, std::string{text}};
    }
    const std::size_t close = text.find_first_of("])}", open + 1);
    const std::string id{trim_view(text.substr(0, open))};
    if (close == std::string_view::npos) {
      return std::pair<std::string, std::string>{id, id};
    }
    std::string label{trim_view(text.substr(open + 1, close - open - 1))};
    if (label.size() >= 2 && label.front() == '"' && label.back() == '"') {
      label = label.substr(1, label.size() - 2);
    }
    return std::pair<std::string, std::string>{id, label};
  };

  for (const auto& line : lines) {
    const std::string_view trimmed = trim_view(line);
    if (trimmed.empty()) {
      continue;
    }
    if (trimmed.rfind("graph ", 0) == 0 || trimmed.rfind("flowchart ", 0) == 0) {
      direction = std::string{trimmed};
      continue;
    }
    if (trimmed.rfind("subgraph", 0) == 0 || trimmed == "end" ||
        trimmed.rfind("classDef", 0) == 0 || trimmed.rfind("class ", 0) == 0 ||
        trimmed.rfind("style ", 0) == 0 || trimmed.rfind("linkStyle", 0) == 0 ||
        trimmed.rfind("click ", 0) == 0) {
      continue;
    }

    std::vector<std::size_t> chain;
    std::size_t start = 0;
    while (true) {
      const std::size_t arrow = trimmed.find("-->", start);
      std::string_view part = arrow == std::string_view::npos
                                  ? trimmed.substr(start)
                                  : trimmed.substr(start, arrow - start);
      part = trim_view(part);
      if (!chain.empty() && !part.empty() && part.front() == '|') {
        const std::size_t close = part.find('|', 1);
        if (close != std::string_view::npos) {
          part = trim_view(part.substr(close + 1));
        }
      }
      if (!part.empty()) {
        const auto [id, label] = parse_node(part);
        chain.push_back(ensure_node(id, label));
      }
      if (arrow == std::string_view::npos) {
        break;
      }
      start = arrow + 3;
    }
    for (std::size_t i = 0; i + 1 < chain.size(); ++i) {
      auto& edges = nodes[chain[i]].next;
      if (std::find(edges.begin(), edges.end(), chain[i + 1]) == edges.end()) {
        edges.push_back(chain[i + 1]);
      }
    }
  }

  if (nodes.empty()) {
    return "  " + paint(raw, theme_.dim) + "\n";
  }

  std::vector<bool> incoming(nodes.size(), false);
  for (const auto& node : nodes) {
    for (std::size_t target : node.next) {
      if (target < incoming.size()) {
        incoming[target] = true;
      }
    }
  }
  std::vector<std::size_t> roots;
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    if (!incoming[i]) {
      roots.push_back(i);
    }
  }
  if (roots.empty()) {
    roots.push_back(0);
  }

  std::string out;
  if (!direction.empty()) {
    out += "  " + paint("[mermaid] " + direction, theme_.dim) + "\n";
  }
  std::vector<bool> visited(nodes.size(), false);
  std::function<void(std::size_t, std::string, bool, bool)> visit =
      [&](std::size_t node, std::string prefix, bool last, bool root) {
        if (node >= nodes.size()) {
          return;
        }
        const bool seen = visited[node];
        visited[node] = true;
        std::string connector;
        if (!root) {
          connector = last ? "\u2514\u2500 " : "\u251c\u2500 ";
        }
        out += "  " + paint(prefix, theme_.dim) + paint(connector, theme_.dim) +
               "[" + paint(nodes[node].label, theme_.accent) + "]";
        if (seen) {
          out += paint(" (cycle)", theme_.dim);
        }
        out += "\n";
        if (seen) {
          return;
        }
        const std::string child_prefix =
            root ? "" : prefix + (last ? "   " : "\u2502  ");
        for (std::size_t i = 0; i < nodes[node].next.size(); ++i) {
          visit(nodes[node].next[i], child_prefix, i + 1 == nodes[node].next.size(), false);
        }
      };
  for (std::size_t i = 0; i < roots.size(); ++i) {
    visit(roots[i], "", i + 1 == roots.size(), true);
  }
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    if (!visited[i]) {
      visit(i, "", true, true);
    }
  }
  return out;
}

std::string MarkdownRenderer::render_mermaid(std::string_view line) const {
  const std::string_view trimmed = trim_view(line);
  if (trimmed.empty()) {
    return "\n";
  }
  if (trimmed.rfind("graph ", 0) == 0 || trimmed.rfind("flowchart ", 0) == 0) {
    return "  " + paint("[mermaid] " + std::string{trimmed}, theme_.dim) + "\n";
  }
  if (trimmed.rfind("subgraph", 0) == 0 || trimmed == "end" ||
      trimmed.rfind("classDef", 0) == 0 || trimmed.rfind("class ", 0) == 0 ||
      trimmed.rfind("style ", 0) == 0 || trimmed.rfind("linkStyle", 0) == 0 ||
      trimmed.rfind("click ", 0) == 0) {
    return "  " + paint(std::string{trimmed}, theme_.dim) + "\n";
  }

  const auto parse_node = [](std::string_view raw) {
    raw = trim_view(raw);
    const std::size_t open = raw.find_first_of("[({");
    if (open == std::string_view::npos) {
      return std::pair<std::string, std::string>{std::string{raw}, std::string{raw}};
    }
    const std::size_t close = raw.find_first_of("])}", open + 1);
    const std::string id{trim_view(raw.substr(0, open))};
    if (close == std::string_view::npos) {
      return std::pair<std::string, std::string>{id, id};
    }
    std::string label{trim_view(raw.substr(open + 1, close - open - 1))};
    if (label.size() >= 2 && label.front() == '"' && label.back() == '"') {
      label = label.substr(1, label.size() - 2);
    }
    return std::pair<std::string, std::string>{id, label};
  };

  std::vector<std::string> labels;
  std::size_t start = 0;
  while (true) {
    const std::size_t arrow = trimmed.find("-->", start);
    std::string_view part = arrow == std::string_view::npos
                                ? trimmed.substr(start)
                                : trimmed.substr(start, arrow - start);
    part = trim_view(part);
    if (!labels.empty() && !part.empty() && part.front() == '|') {
      const std::size_t close = part.find('|', 1);
      if (close != std::string_view::npos) {
        part = trim_view(part.substr(close + 1));
      }
    }
    if (!part.empty()) {
      labels.push_back(parse_node(part).second);
    }
    if (arrow == std::string_view::npos) {
      break;
    }
    start = arrow + 3;
  }
  if (labels.size() < 2) {
    return "  " + paint(std::string{trimmed}, theme_.dim) + "\n";
  }

  std::string out{"  "};
  for (std::size_t i = 0; i < labels.size(); ++i) {
    out += paint(labels[i], theme_.accent);
    if (i + 1 < labels.size()) {
      out += paint(" \u2192 ", theme_.dim);
    }
  }
  return out + "\n";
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
    if (code_language_ == "mermaid") {
      return render_mermaid(line);
    }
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
        in_code_ = true;
        if (code_language_ == "mermaid") {
          in_mermaid_ = true;
          mermaid_lines_.clear();
        }
      } else {
        if (in_mermaid_) {
          out += render_mermaid_block(mermaid_lines_);
          mermaid_lines_.clear();
          in_mermaid_ = false;
        }
        in_code_ = false;
        code_language_.clear();
      }
      out += render_line(line);
    } else if (in_mermaid_) {
      mermaid_lines_.push_back(std::string{line});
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
