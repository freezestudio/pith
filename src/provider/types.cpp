#include "provider/types.hpp"
#include "base/json.hpp"

#include "base/utf8.hpp"

#include <stdexcept>
#include <utility>

namespace pi::provider {

namespace {

constexpr double kMillion = 1'000'000.0;

} // namespace

std::string_view error_kind_name(ErrorKind kind) noexcept {
  switch (kind) {
    case ErrorKind::Unknown:
      return "unknown";
    case ErrorKind::Aborted:
      return "aborted";
    case ErrorKind::Auth:
      return "auth";
    case ErrorKind::BadRequest:
      return "bad-request";
    case ErrorKind::RateLimit:
      return "rate-limit";
    case ErrorKind::ServerError:
      return "server-error";
    case ErrorKind::Network:
      return "network";
    case ErrorKind::Overloaded:
      return "overloaded";
  }
  return "unknown";
}

std::string_view api_name(Api api) noexcept {
  switch (api) {
    case Api::OpenAiCompletions:
      return "openai-completions";
    case Api::AnthropicMessages:
      return "anthropic-messages";
    case Api::OpenAiResponses:
      return "openai-responses";
    case Api::GoogleGenerativeAi:
      return "google-generative-ai";
    case Api::AzureOpenAiCompletions:
      return "azure-openai-completions";
    case Api::AzureOpenAiResponses:
      return "azure-openai-responses";
    case Api::AwsBedrock:
      return "bedrock-converse-stream";
  }
  return "unknown";
}

void apply_cost(Usage& usage, const CostRates& rates) {
  double input = rates.input;
  double output = rates.output;
  double cache_read = rates.cache_read;
  double cache_write = rates.cache_write;
  if (!rates.tiers.empty()) {
    const std::int64_t request_input =
        usage.input_tokens + usage.cache_read_tokens + usage.cache_write_tokens;
    const CostTier* selected = nullptr;
    for (const auto& tier : rates.tiers) {
      if (request_input > tier.input_tokens_above &&
          (selected == nullptr || tier.input_tokens_above > selected->input_tokens_above)) {
        selected = &tier;
      }
    }
    if (selected != nullptr) {
      input = selected->input;
      output = selected->output;
      cache_read = selected->cache_read;
      cache_write = selected->cache_write;
    }
  }
  usage.cost_input = static_cast<double>(usage.input_tokens) * input / kMillion;
  usage.cost_output = static_cast<double>(usage.output_tokens) * output / kMillion;
  usage.cost_cache_read = static_cast<double>(usage.cache_read_tokens) * cache_read / kMillion;
  const std::int64_t long_write =
      std::min(usage.cache_write_1h_tokens, usage.cache_write_tokens);
  const std::int64_t short_write = usage.cache_write_tokens - long_write;
  usage.cost_cache_write =
      (static_cast<double>(short_write) * cache_write +
       static_cast<double>(long_write) * input * 2.0) /
      kMillion;
  usage.cost =
      usage.cost_input + usage.cost_output + usage.cost_cache_read + usage.cost_cache_write;
}

void apply_sampling_params(Json& body, const Config& config, const ChatRequest& request) {
  const auto merge = [&body](const Json& params) {
    if (!params.is_object()) {
      return;
    }
    for (const auto& [key, value] : params.items()) {
      body[key] = value;
    }
  };
  merge(config.sampling_params);
  std::string level = request.thinking ? request.thinking_level : "off";
  if (level.empty()) {
    level = "off";
  }
  const auto it = config.sampling_params_by_thinking_level.find(level);
  if (it != config.sampling_params_by_thinking_level.end()) {
    merge(*it);
  }
}

void append_session_affinity_headers(std::vector<std::string>& headers,
                                     const std::string& session_id, bool send,
                                     const std::string& format, SessionAffinityStyle style) {
  if (session_id.empty()) {
    return;
  }
  if (style == SessionAffinityStyle::OpenAiResponses) {
    // pi 的 Responses 不使用 sendSessionAffinityHeaders 开关，格式决定头集合。
    if (format == "openrouter") {
      headers.push_back("x-session-id: " + session_id);
    } else {
      if (format == "openai") {
        headers.push_back("session-id: " + session_id);
      }
      headers.push_back("x-client-request-id: " + session_id);
    }
    return;
  }
  if (!send) {
    return;
  }
  if (style == SessionAffinityStyle::Anthropic) {
    headers.push_back((format == "openrouter" ? "x-session-id: " : "x-session-affinity: ") +
                      session_id);
    return;
  }
  // OpenAI Chat Completions。
  if (format == "openrouter") {
    headers.push_back("x-session-id: " + session_id);
  } else {
    if (format == "openai") {
      headers.push_back("session_id: " + session_id);
    }
    headers.push_back("x-client-request-id: " + session_id);
    headers.push_back("x-session-affinity: " + session_id);
  }
}

std::string clamp_prompt_cache_key(std::string_view key, std::size_t max_codepoints) {
  std::size_t count = 0;
  std::size_t offset = 0;
  while (offset < key.size()) {
    if (count == max_codepoints) {
      return std::string{key.substr(0, offset)};
    }
    offset += pi::utf8::decode(key, offset).length;
    ++count;
  }
  return std::string{key};
}

void enforce_request_limit(const Json& body, const Config& config) {
  if (config.max_request_bytes <= 0) {
    return;
  }
  const std::size_t size = dump_json(body).size();
  if (static_cast<std::int64_t>(size) > config.max_request_bytes) {
    throw ProviderError(ErrorKind::BadRequest,
                        "请求体超过 inputLimits.maxRequestBytes: " + std::to_string(size) +
                            " > " + std::to_string(config.max_request_bytes));
  }
}

Json usage_to_json(const Usage& usage) {
  Json out = Json::object();
  out["input"] = usage.input_tokens;
  out["output"] = usage.output_tokens;
  out["cacheRead"] = usage.cache_read_tokens;
  out["cacheWrite"] = usage.cache_write_tokens;
  if (usage.cache_write_1h_tokens > 0) {
    out["cacheWrite1h"] = usage.cache_write_1h_tokens;
  }
  out["reasoning"] = usage.reasoning_tokens;
  out["totalTokens"] = usage.total_tokens;
  out["cost"] = Json{{"input", usage.cost_input},
                     {"output", usage.cost_output},
                     {"cacheRead", usage.cost_cache_read},
                     {"cacheWrite", usage.cost_cache_write},
                     {"total", usage.cost}};
  return out;
}

Json ToolCall::parsed_arguments() const {
  if (arguments.empty()) {
    return Json::object();
  }
  Json parsed = Json::parse(arguments, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    return Json{{"__raw", arguments}};
  }
  return parsed;
}

Json ChatResult::to_session_message(std::int64_t timestamp_ms) const {
  Json content = Json::array();

  if (!thinking.empty() || !thinking_signature.empty()) {
    Json block = Json::object();
    block["type"] = "thinking";
    block["thinking"] = thinking;
    if (!thinking_signature.empty()) {
      block["thinkingSignature"] = thinking_signature;
    }
    content.push_back(std::move(block));
  }

  if (!text.empty()) {
    Json block = Json::object();
    block["type"] = "text";
    block["text"] = text;
    if (!text_signature.empty()) {
      block["textSignature"] = text_signature;
    }
    content.push_back(std::move(block));
  }

  for (const auto& call : tool_calls) {
    Json block = Json::object();
    block["type"] = "toolCall";
    block["id"] = call.id;
    block["name"] = call.name;
    block["arguments"] = call.parsed_arguments();
    if (!call.thought_signature.empty()) {
      block["thoughtSignature"] = call.thought_signature;
    }
    content.push_back(std::move(block));
  }

  Json usage_json = usage_to_json(usage);

  Json message = Json::object();
  message["role"] = "assistant";
  message["content"] = std::move(content);
  message["api"] = api;
  message["provider"] = provider;
  message["model"] = model;
  message["usage"] = std::move(usage_json);
  message["stopReason"] = stop_reason;
  if (!response_id.empty()) {
    message["responseId"] = response_id;
  }
  message["timestamp"] = timestamp_ms;
  return message;
}

std::string map_stop_reason(Api api, std::string_view raw) {
  if (api == Api::OpenAiCompletions) {
    if (raw == "tool_calls" || raw == "function_call") {
      return "toolUse";
    }
    if (raw == "stop") {
      return "stop";
    }
    if (raw == "length") {
      return "length";
    }
    // 部分 OpenAI 兼容服务（以及网关）用别的词表达同样的语义：
    // 不映射会让 agent 把正常的截断当成错误。
    if (raw == "max_tokens") {
      return "length";
    }
    if (raw == "end_turn" || raw == "stop_sequence") {
      return "stop";
    }
    if (raw == "aborted") {
      return "aborted";
    }
    if (raw == "insufficient_system_resource" || raw == "content_filter" ||
        raw == "content_filtered" || raw == "safety") {
      return "error";
    }
    return std::string{raw};
  }

  if (raw == "tool_use") {
    return "toolUse";
  }
  if (raw == "end_turn" || raw == "stop_sequence") {
    return "stop";
  }
  if (raw == "max_tokens") {
    return "length";
  }
  if (raw == "refusal") {
    return "error";
  }
  return std::string{raw};
}

} // namespace pi::provider
