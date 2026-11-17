#include "tool/tool_search.hpp"

#include "base/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace pi::tool {

namespace {

constexpr int kDefaultLimit = 8;
constexpr int kMaxLimit = 20;

std::string lower_ascii(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const unsigned char c : text) {
    out.push_back(c < 0x80 ? static_cast<char>(std::tolower(c)) : static_cast<char>(c));
  }
  return out;
}

void flush_token(std::string& current, std::vector<std::string>& out) {
  if (!current.empty()) {
    out.push_back(std::move(current));
    current.clear();
  }
}

// ASCII 按字母/数字/下划线切分；非 ASCII 每个码点作为一个词（覆盖中文无空格查询）。
std::vector<std::string> tokenize(std::string_view text) {
  std::vector<std::string> out;
  std::string current;
  for (std::size_t i = 0; i < text.size();) {
    const auto c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
      if (std::isalnum(c) != 0 || c == '_') {
        current.push_back(static_cast<char>(std::tolower(c)));
      } else {
        flush_token(current, out);
      }
      ++i;
      continue;
    }
    flush_token(current, out);
    const auto decoded = utf8::decode(text, i);
    out.emplace_back(text.substr(i, decoded.length));
    i += decoded.length;
  }
  flush_token(current, out);

  std::unordered_set<std::string> seen;
  std::vector<std::string> unique;
  unique.reserve(out.size());
  for (auto& token : out) {
    if (!token.empty() && seen.insert(token).second) {
      unique.push_back(std::move(token));
    }
  }
  return unique;
}

void collect_schema_text(const agent::Json& value, std::string& out) {
  if (value.is_array()) {
    for (const auto& item : value) {
      collect_schema_text(item, out);
    }
    return;
  }
  if (!value.is_object()) {
    return;
  }
  if (const auto it = value.find("description"); it != value.end() && it->is_string()) {
    out += ' ';
    out += it->get<std::string>();
  }
  if (const auto props = value.find("properties");
      props != value.end() && props->is_object()) {
    for (const auto& [name, schema] : props->items()) {
      out += ' ';
      out += name;
      collect_schema_text(schema, out);
    }
  }
  for (const char* key : {"items", "anyOf", "oneOf", "allOf", "additionalProperties"}) {
    if (const auto it = value.find(key); it != value.end()) {
      collect_schema_text(*it, out);
    }
  }
}

std::string local_name(const std::string& name) {
  const std::size_t pos = name.rfind("__");
  return pos == std::string::npos ? name : name.substr(pos + 2);
}

std::size_t count_occurrences(std::string_view text, std::string_view term) {
  if (term.empty()) {
    return 0;
  }
  std::size_t count = 0;
  std::size_t pos = 0;
  while ((pos = text.find(term, pos)) != std::string_view::npos) {
    ++count;
    pos += term.size();
  }
  return count;
}

double score_tool(const agent::Tool& tool, const std::string& query,
                  const std::string& document) {
  const std::string name = lower_ascii(tool.name());
  const std::string local = local_name(name);
  const std::string ns = lower_ascii(tool.namespace_name());
  const std::string lower_query = lower_ascii(query);

  double score = 0.0;
  if (name == lower_query || local == lower_query ||
      name.ends_with("__" + lower_query)) {
    score += 100.0;
  }
  for (const auto& term : tokenize(query)) {
    if (local == term) {
      score += 12.0;
    } else if (local.find(term) != std::string::npos) {
      score += 8.0;
    } else if (name.find(term) != std::string::npos) {
      score += 6.0;
    } else if (!ns.empty() && ns.find(term) != std::string::npos) {
      score += 3.0;
    } else {
      const std::size_t hits = count_occurrences(document, term);
      if (hits > 0) {
        score += 2.0 + std::min<std::size_t>(hits, 3) * 0.5;
      }
    }
  }
  return score;
}

struct Candidate {
  agent::Tool* tool = nullptr;
  std::string name;
  std::string description;
  std::string namespace_name;
  double score = 0.0;
};

std::string clip(std::string text, std::size_t max_bytes) {
  if (text.size() <= max_bytes) {
    return text;
  }
  std::size_t end = max_bytes;
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
    --end;
  }
  text.resize(end);
  text += "...";
  return text;
}

class ToolSearchTool final : public agent::Tool {
public:
  explicit ToolSearchTool(agent::ToolRegistry& registry) : registry_(registry) {}

  [[nodiscard]] std::string_view name() const noexcept override { return "tool_search"; }

  [[nodiscard]] std::string_view description() const noexcept override {
    return "Search tools that are not currently declared (for example MCP tools) and load them "
           "for the next turn. Use a short natural-language query or a tool name.";
  }

  [[nodiscard]] agent::Json parameters() const override {
    return agent::Json::parse(R"json({
      "type": "object",
      "properties": {
        "query": {"type": "string", "description": "What you want to do, or part of a tool name."},
        "limit": {"type": "integer", "minimum": 1, "maximum": 20, "description": "Maximum tools to load (default 8)."}
      },
      "required": ["query"]
    })json");
  }

  [[nodiscard]] bool available() const override { return registry_.has_deferred(); }

  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override {
    if (!arguments.is_object()) {
      return agent::ToolResult{"tool_search 参数必须是对象", true, agent::Json::object()};
    }
    std::string query;
    if (const auto it = arguments.find("query"); it != arguments.end() && it->is_string()) {
      query = it->get<std::string>();
    }
    const auto first = query.find_first_not_of(" \t\r\n");
    const auto last = query.find_last_not_of(" \t\r\n");
    if (first == std::string::npos) {
      return agent::ToolResult{"tool_search 需要非空 query", true, agent::Json::object()};
    }
    query = query.substr(first, last - first + 1);

    int limit = kDefaultLimit;
    if (const auto it = arguments.find("limit"); it != arguments.end() && it->is_number()) {
      limit = it->get<int>();
    }
    limit = std::clamp(limit, 1, kMaxLimit);

    agent::ToolRegistry* registry = context.registry != nullptr ? context.registry : &registry_;
    std::vector<agent::Tool*> deferred = registry->deferred_tools();
    if (deferred.empty()) {
      return agent::ToolResult{"没有待加载的工具；当前所有工具都已声明。", false,
                               agent::Json::object()};
    }

    std::vector<Candidate> candidates;
    candidates.reserve(deferred.size());
    for (agent::Tool* tool : deferred) {
      std::string document = lower_ascii(tool->description());
      document += ' ';
      document += lower_ascii(tool->namespace_name());
      collect_schema_text(tool->parameters(), document);
      document = lower_ascii(document);
      const double score = score_tool(*tool, query, document);
      if (score <= 0.0) {
        continue;
      }
      candidates.push_back(Candidate{tool, std::string{tool->name()},
                                     std::string{tool->description()},
                                     std::string{tool->namespace_name()}, score});
    }

    if (candidates.empty()) {
      return agent::ToolResult{"没有匹配 \"" + query +
                                   "\" 的未加载工具；可以换一个更宽泛的描述。",
                               false, agent::Json::object()};
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
      if (a.score != b.score) {
        return a.score > b.score;
      }
      return a.name < b.name;
    });
    if (candidates.size() > static_cast<std::size_t>(limit)) {
      candidates.resize(static_cast<std::size_t>(limit));
    }

    std::string text = "Loaded " + std::to_string(candidates.size()) + " tool(s):\n";
    agent::Json loaded = agent::Json::array();
    bool activated = false;
    for (const auto& candidate : candidates) {
      activated = registry->activate(candidate.name) || activated;
      loaded.push_back(candidate.name);
      text += "- " + candidate.name + ": " + clip(candidate.description, 240);
      if (!candidate.namespace_name.empty()) {
        text += " [" + candidate.namespace_name + "]";
      }
      text += '\n';
    }
    text += "They are declared for the next turn.";
    if (activated && context.on_tools_changed) {
      context.on_tools_changed();
    }
    return agent::ToolResult{std::move(text), false, agent::Json{{"loaded", std::move(loaded)}}};
  }

private:
  agent::ToolRegistry& registry_;
};

} // namespace

std::shared_ptr<agent::Tool> make_tool_search(agent::ToolRegistry& registry) {
  return std::make_shared<ToolSearchTool>(registry);
}

} // namespace pi::tool
