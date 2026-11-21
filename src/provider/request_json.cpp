#include "provider/request_json.hpp"

namespace pi::provider {

namespace {

std::string cache_retention_name(CacheRetention retention) {
  switch (retention) {
    case CacheRetention::Short:
      return "short";
    case CacheRetention::Long:
      return "long";
    case CacheRetention::None:
      break;
  }
  return "none";
}

CacheRetention parse_cache_retention(const std::string& name) {
  if (name == "short") {
    return CacheRetention::Short;
  }
  if (name == "long") {
    return CacheRetention::Long;
  }
  return CacheRetention::None;
}

} // namespace

Json chat_request_to_json(const ChatRequest& request) {
  Json tools = Json::array();
  for (const auto& tool : request.tools) {
    tools.push_back(Json{{"name", tool.name},
                         {"description", tool.description},
                         {"parameters", tool.parameters}});
  }
  Json messages = Json::array();
  for (const auto& message : request.messages) {
    messages.push_back(message);
  }
  Json payload{{"provider", request.provider},
               {"model", request.model},
               {"system", request.system},
               {"messages", std::move(messages)},
               {"tools", std::move(tools)},
               {"thinking", request.thinking},
               {"thinkingLevel", request.thinking_level},
               {"effort", request.effort},
               {"maxTokens", request.max_tokens},
               {"temperature", request.temperature.has_value()
                                   ? Json(*request.temperature)
                                   : Json(nullptr)},
               {"cacheRetention", cache_retention_name(request.cache_retention)}};
  return payload;
}

void apply_chat_request_json(const Json& payload, ChatRequest& request) {
  if (!payload.is_object()) {
    return;
  }
  if (const auto it = payload.find("provider"); it != payload.end() && it->is_string()) {
    request.provider = it->get<std::string>();
  }
  if (const auto it = payload.find("model"); it != payload.end() && it->is_string()) {
    request.model = it->get<std::string>();
  }
  if (const auto it = payload.find("system"); it != payload.end() && it->is_string()) {
    request.system = it->get<std::string>();
  }
  if (const auto it = payload.find("messages"); it != payload.end() && it->is_array()) {
    request.messages.clear();
    for (const auto& message : *it) {
      if (message.is_object()) {
        request.messages.push_back(message);
      }
    }
  }
  if (const auto it = payload.find("tools"); it != payload.end() && it->is_array()) {
    request.tools.clear();
    for (const auto& tool : *it) {
      if (!tool.is_object()) {
        continue;
      }
      ToolSpec spec;
      spec.name = tool.value("name", "");
      if (spec.name.empty()) {
        continue;
      }
      spec.description = tool.value("description", "");
      if (const auto params = tool.find("parameters");
          params != tool.end() && params->is_object()) {
        spec.parameters = *params;
      }
      request.tools.push_back(std::move(spec));
    }
  }
  if (const auto it = payload.find("thinking"); it != payload.end() && it->is_boolean()) {
    request.thinking = it->get<bool>();
  }
  if (const auto it = payload.find("thinkingLevel"); it != payload.end() && it->is_string()) {
    request.thinking_level = it->get<std::string>();
  }
  if (const auto it = payload.find("effort"); it != payload.end() && it->is_string()) {
    request.effort = it->get<std::string>();
  }
  if (const auto it = payload.find("maxTokens"); it != payload.end() && it->is_number_integer()) {
    request.max_tokens = it->get<std::int64_t>();
  }
  if (const auto it = payload.find("temperature"); it != payload.end()) {
    if (it->is_number()) {
      request.temperature = it->get<double>();
    } else if (it->is_null()) {
      request.temperature.reset();
    }
  }
  if (const auto it = payload.find("cacheRetention"); it != payload.end() && it->is_string()) {
    request.cache_retention = parse_cache_retention(it->get<std::string>());
  }
}

} // namespace pi::provider
