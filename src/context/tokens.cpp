#include "context/tokens.hpp"
#include "base/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>

namespace pi::context {

namespace {

using Json = provider::Json;

std::int64_t ceil_tokens(std::size_t chars) {
  return static_cast<std::int64_t>(std::ceil(static_cast<double>(chars) / kCharsPerToken));
}

std::size_t text_chars(const Json& content) {
  if (content.is_string()) {
    return content.get_ref<const std::string&>().size();
  }
  if (!content.is_array()) {
    return 0;
  }
  std::size_t chars = 0;
  for (const auto& block : content) {
    if (!block.is_object()) {
      continue;
    }
    const std::string type = block.value("type", "");
    if (type == "text") {
      chars += block.value("text", "").size();
    } else if (type == "thinking") {
      chars += block.value("thinking", "").size();
    } else if (type == "image") {
      chars += 4800;
    }
  }
  return chars;
}

std::int64_t usage_total(const Json& usage) {
  if (!usage.is_object()) {
    return 0;
  }
  const auto total = usage.find("totalTokens");
  if (total != usage.end() && total->is_number() && total->get<double>() > 0) {
    return total->get<std::int64_t>();
  }
  std::int64_t sum = 0;
  for (const char* key : {"input", "output", "cacheRead", "cacheWrite"}) {
    const auto it = usage.find(key);
    if (it != usage.end() && it->is_number()) {
      sum += it->get<std::int64_t>();
    }
  }
  return sum;
}

std::int64_t estimate_tools_tokens(const std::vector<provider::ToolSpec>& tools) {
  if (tools.empty()) {
    return 0;
  }
  Json array = Json::array();
  for (const auto& tool : tools) {
    array.push_back(Json{
        {"name", tool.name}, {"description", tool.description}, {"parameters", tool.parameters}});
  }
  return estimate_text_tokens(dump_json(array));
}

} // namespace

std::int64_t estimate_text_tokens(std::string_view text) {
  return ceil_tokens(text.size());
}

std::int64_t estimate_message_tokens(const Json& message) {
  if (!message.is_object()) {
    return 0;
  }
  const std::string role = message.value("role", "");
  if (role == "system") {
    std::int64_t tokens = 0;
    const auto content = message.find("content");
    if (content != message.end() && content->is_string()) {
      tokens += estimate_text_tokens(content->get_ref<const std::string&>());
    }
    if (const auto sections = message.find("sections");
        sections != message.end() && sections->is_object()) {
      for (const auto& [name, value] : sections->items()) {
        (void)name;
        if (value.is_string()) {
          tokens += estimate_text_tokens(value.get_ref<const std::string&>());
        }
      }
    }
    for (const char* key : {"toolsAdded", "toolsRemoved"}) {
      const auto it = message.find(key);
      if (it != message.end()) {
        tokens += estimate_text_tokens(dump_json(*it));
      }
    }
    return tokens;
  }

  const auto content = message.find("content");
  std::size_t chars = content == message.end() ? 0 : text_chars(*content);
  if (role == "assistant" && content != message.end() && content->is_array()) {
    for (const auto& block : *content) {
      if (block.is_object() && block.value("type", "") == "toolCall") {
        chars += block.value("name", "").size();
        const auto args = block.find("arguments");
        if (args != block.end()) {
          chars += dump_json(*args).size();
        }
      }
    }
  }
  return ceil_tokens(chars);
}

std::int64_t estimate_messages_tokens(const std::vector<provider::Json>& messages) {
  std::int64_t total = 0;
  for (const auto& message : messages) {
    total += estimate_message_tokens(message);
  }
  return total;
}

ContextEstimate estimate_context_tokens(const std::vector<provider::Json>& messages,
                                        std::string_view system,
                                        const std::vector<provider::ToolSpec>& tools) {
  const std::int64_t prefix = estimate_text_tokens(system) + estimate_tools_tokens(tools);

  std::size_t last_usage_index = messages.size();
  std::int64_t usage_tokens = 0;
  for (std::size_t i = 0; i < messages.size(); ++i) {
    const auto& message = messages[i];
    if (!message.is_object() || message.value("role", "") != "assistant") {
      continue;
    }
    const std::string stop = message.value("stopReason", "");
    if (stop == "aborted" || stop == "error") {
      continue;
    }
    const auto usage = message.find("usage");
    if (usage == message.end()) {
      continue;
    }
    const std::int64_t total = usage_total(*usage);
    if (total > 0) {
      last_usage_index = i;
      usage_tokens = total;
    }
  }

  ContextEstimate estimate;
  if (last_usage_index < messages.size()) {
    // usage 已包含当时的 system + tools；再叠加 prefix 会重复计费。
    std::int64_t trailing = 0;
    for (std::size_t i = last_usage_index + 1; i < messages.size(); ++i) {
      trailing += estimate_message_tokens(messages[i]);
    }
    estimate.usage_tokens = usage_tokens;
    estimate.trailing_tokens = trailing;
    estimate.tokens = usage_tokens + trailing;
  } else {
    std::int64_t total = prefix;
    for (const auto& message : messages) {
      total += estimate_message_tokens(message);
    }
    estimate.trailing_tokens = total;
    estimate.tokens = total;
  }
  return estimate;
}

} // namespace pi::context
