#include "provider/anthropic.hpp"

#include "provider/retry.hpp"

#include "provider/http.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace pi::provider {

namespace {

// Anthropic 要求 max_tokens 必填；调用方未给时用此兜底（与 models.json 默认一致）。
constexpr std::int64_t kDefaultMaxTokens = 16'384;
// thinking 预算至少 1024，且必须给答案留出空间（pi 的 MIN_ANSWER_TOKENS）。
constexpr std::int64_t kMinThinkingBudget = 1'024;
constexpr std::int64_t kMinAnswerTokens = 1'024;

// 与 pi 的 DEFAULT_THINKING_BUDGETS 对齐；xhigh/max 归入 high。
std::int64_t thinking_budget_for_level(std::string_view level) {
  if (level == "minimal") {
    return 1'024;
  }
  if (level == "low") {
    return 2'048;
  }
  if (level == "medium") {
    return 8'192;
  }
  return 16'384;
}

std::string blocks_text(const Json& content) {
  if (content.is_string()) {
    return content.get<std::string>();
  }
  if (!content.is_array()) {
    return {};
  }
  std::string out;
  for (const auto& block : content) {
    if (block.value("type", "") == "text") {
      out += block.value("text", "");
    }
  }
  return out;
}

Json tool_use_input(const Json& block) {
  const auto it = block.find("arguments");
  if (it == block.end()) {
    return Json::object();
  }
  if (it->is_object()) {
    return *it;
  }
  if (it->is_string()) {
    Json parsed = Json::parse(it->get<std::string>(), nullptr, false);
    if (!parsed.is_discarded() && parsed.is_object()) {
      return parsed;
    }
  }
  return Json::object();
}

Json anthropic_content_blocks(const Json& content, bool assistant) {
  Json blocks = Json::array();
  if (content.is_string()) {
    blocks.push_back(Json{{"type", "text"}, {"text", content.get<std::string>()}});
    return blocks;
  }
  if (!content.is_array()) {
    return blocks;
  }

  for (const auto& block : content) {
    const std::string type = block.value("type", "");
    if (type == "text") {
      const std::string text = block.value("text", "");
      if (!text.empty() || !assistant) {
        blocks.push_back(Json{{"type", "text"}, {"text", text}});
      }
    } else if (type == "image") {
      Json source = Json::object();
      source["type"] = "base64";
      source["media_type"] = block.value("mimeType", "image/png");
      source["data"] = block.value("data", "");
      blocks.push_back(Json{{"type", "image"}, {"source", std::move(source)}});
    } else if (type == "thinking" && assistant) {
      // 缺少签名时 DeepSeek 可能拒绝回放，直接跳过。
      const std::string signature = block.value("thinkingSignature", "");
      if (!signature.empty()) {
        blocks.push_back(Json{{"type", "thinking"},
                              {"thinking", block.value("thinking", "")},
                              {"signature", signature}});
      }
    } else if (type == "toolCall") {
      blocks.push_back(Json{{"type", "tool_use"},
                            {"id", block.value("id", "")},
                            {"name", block.value("name", "")},
                            {"input", tool_use_input(block)}});
    }
  }
  return blocks;
}

Json tool_result_block(const Json& message) {
  Json content = Json::array();
  const Json blocks = message.value("content", Json::array());
  if (blocks.is_string()) {
    content.push_back(Json{{"type", "text"}, {"text", blocks.get<std::string>()}});
  } else if (blocks.is_array()) {
    for (const auto& block : blocks) {
      const std::string type = block.value("type", "");
      if (type == "text") {
        content.push_back(Json{{"type", "text"}, {"text", block.value("text", "")}});
      } else if (type == "image") {
        Json source = Json::object();
        source["type"] = "base64";
        source["media_type"] = block.value("mimeType", "image/png");
        source["data"] = block.value("data", "");
        content.push_back(Json{{"type", "image"}, {"source", std::move(source)}});
      }
    }
  }
  if (content.empty()) {
    content.push_back(Json{{"type", "text"}, {"text", ""}});
  }

  Json out = Json::object();
  out["type"] = "tool_result";
  out["tool_use_id"] = message.value("toolCallId", "");
  out["content"] = std::move(content);
  if (message.value("isError", false)) {
    out["is_error"] = true;
  }
  return out;
}

std::string trim_trailing_slash(std::string url) {
  while (!url.empty() && url.back() == '/') {
    url.pop_back();
  }
  return url;
}

} // namespace

Json to_anthropic_message(const Json& pi_message) {
  const std::string role = pi_message.value("role", "");
  const Json content = pi_message.value("content", Json::array());

  if (role == "assistant") {
    return Json{{"role", "assistant"}, {"content", anthropic_content_blocks(content, true)}};
  }
  return Json{{"role", "user"}, {"content", anthropic_content_blocks(content, false)}};
}

Json build_anthropic_messages(const std::vector<Json>& pi_messages) {
  Json messages = Json::array();
  bool merge_tool_results = false;

  for (const auto& message : pi_messages) {
    const std::string role = message.value("role", "");
    if (role == "system") {
      continue; // 由 system 字段承载
    }

    if (role == "toolResult") {
      Json block = tool_result_block(message);
      if (merge_tool_results && !messages.empty()) {
        messages.back()["content"].push_back(std::move(block));
      } else {
        messages.push_back(Json{{"role", "user"}, {"content", Json::array({std::move(block)})}});
        merge_tool_results = true;
      }
      continue;
    }

    if (role == "assistant") {
      // 跳过失败/中止轮次留下的空 assistant 消息，Anthropic 不接受空 content。
      Json blocks = anthropic_content_blocks(message.value("content", Json::array()), true);
      if (blocks.empty()) {
        continue;
      }
      messages.push_back(Json{{"role", "assistant"}, {"content", std::move(blocks)}});
      merge_tool_results = false;
      continue;
    }

    messages.push_back(to_anthropic_message(message));
    merge_tool_results = false;
  }

  return messages;
}

namespace {

Json cache_control_for(const ChatRequest& request) {
  if (request.cache_retention == CacheRetention::None) {
    return Json();
  }
  Json control = Json{{"type", "ephemeral"}};
  if (request.cache_retention == CacheRetention::Long) {
    control["ttl"] = "1h";
  }
  return control;
}

void apply_message_cache_control(Json& messages, const Json& control) {
  if (control.is_null() || messages.empty() || !messages.back().is_object()) {
    return;
  }
  Json& last = messages.back();
  if (last.value("role", "") != "user") {
    return;
  }
  const auto content = last.find("content");
  if (content == last.end() || !content->is_array() || content->empty()) {
    return;
  }
  Json& block = content->back();
  if (!block.is_object()) {
    return;
  }
  const std::string type = block.value("type", "");
  if (type == "text" || type == "image" || type == "tool_result") {
    block["cache_control"] = control;
  }
}

} // namespace

std::string anthropic_messages_url(std::string_view base_url) {
  return trim_trailing_slash(std::string{base_url}) + "/v1/messages";
}

Json build_anthropic_body(const Config& config, const ChatRequest& request) {
  std::string system = request.system;
  for (const auto& message : request.messages) {
    if (message.value("role", "") != "system") {
      continue;
    }
    const std::string text = blocks_text(message.value("content", Json::array()));
    if (text.empty()) {
      continue;
    }
    if (!system.empty()) {
      system += "\n\n";
    }
    system += text;
  }

  const Json cache_control = cache_control_for(request);

  Json body = Json::object();
  body["model"] = config.model;
  Json messages = build_anthropic_messages(request.messages);
  if (!cache_control.is_null()) {
    apply_message_cache_control(messages, cache_control);
  }
  body["messages"] = std::move(messages);
  body["stream"] = true;
  std::int64_t max_tokens = request.max_tokens > 0 ? request.max_tokens : kDefaultMaxTokens;
  if (request.thinking && config.force_adaptive_thinking) {
    // Claude Opus 4.7+ / 自适应模型：由模型决定思考量，effort 走 output_config。
    body["thinking"] = Json{{"type", "adaptive"}, {"display", "summarized"}};
    if (!request.effort.empty()) {
      body["output_config"] = Json{{"effort", request.effort}};
    }
  } else if (request.thinking) {
    // 旧模型：budget_tokens 必填，且要给答案留出至少 1024 token。
    if (max_tokens < kMinThinkingBudget + kMinAnswerTokens) {
      max_tokens = kMinThinkingBudget + kMinAnswerTokens;
    }
    const std::int64_t budget =
        std::min(thinking_budget_for_level(request.thinking_level),
                 max_tokens - kMinAnswerTokens);
    body["thinking"] =
        Json{{"type", "enabled"}, {"budget_tokens", budget}, {"display", "summarized"}};
  } else {
    body["thinking"] = Json{{"type", "disabled"}};
  }
  body["max_tokens"] = max_tokens;
  if (!system.empty() || config.oauth_identity) {
    // OAuth（Claude Pro/Max）必须带上 Claude Code 身份块，否则会被拒绝。
    if (config.oauth_identity) {
      Json blocks = Json::array();
      Json identity{{"type", "text"},
                    {"text", "You are Claude Code, Anthropic's official CLI for Claude."}};
      if (!cache_control.is_null()) {
        identity["cache_control"] = cache_control;
      }
      blocks.push_back(std::move(identity));
      if (!system.empty()) {
        Json prompt{{"type", "text"}, {"text", std::move(system)}};
        if (!cache_control.is_null()) {
          prompt["cache_control"] = cache_control;
        }
        blocks.push_back(std::move(prompt));
      }
      body["system"] = std::move(blocks);
    } else if (cache_control.is_null()) {
      body["system"] = std::move(system);
    } else {
      body["system"] = Json::array(
          {Json{{"type", "text"}, {"text", std::move(system)}, {"cache_control", cache_control}}});
    }
  }
  if (request.temperature.has_value() && !request.thinking && config.supports_temperature) {
    body["temperature"] = *request.temperature;
  }

  if (!request.tools.empty()) {
    Json tools = Json::array();
    for (const auto& tool : request.tools) {
      Json item = Json::object();
      item["name"] = tool.name;
      item["description"] = tool.description;
      item["input_schema"] = tool.parameters;
      tools.push_back(std::move(item));
    }
    if (!cache_control.is_null() && !tools.empty()) {
      tools.back()["cache_control"] = cache_control;
    }
    body["tools"] = std::move(tools);
  }

  enforce_request_limit(body, config);
  return body;
}

AnthropicStreamParser::AnthropicStreamParser(EventCallback on_event)
    : on_event_(std::move(on_event)) {}

void AnthropicStreamParser::feed(std::string_view bytes) {
  sse_.feed(bytes, [this](pi::sse::Event&& event) { handle_sse(std::move(event)); });
}

void AnthropicStreamParser::emit(const StreamEvent& event) {
  if (on_event_) {
    on_event_(event);
  }
}

void AnthropicStreamParser::parse_usage(const Json& usage) {
  if (const auto it = usage.find("input_tokens"); it != usage.end() && it->is_number_integer()) {
    result_.usage.input_tokens = it->get<std::int64_t>();
  }
  if (const auto it = usage.find("cache_read_input_tokens");
      it != usage.end() && it->is_number_integer()) {
    result_.usage.cache_read_tokens = it->get<std::int64_t>();
  }
  if (const auto it = usage.find("cache_creation_input_tokens");
      it != usage.end() && it->is_number_integer()) {
    result_.usage.cache_write_tokens = it->get<std::int64_t>();
  }
  if (const auto creation = usage.find("cache_creation");
      creation != usage.end() && creation->is_object()) {
    result_.usage.cache_write_1h_tokens =
        creation->value("ephemeral_1h_input_tokens", std::int64_t{0});
  }
  if (const auto it = usage.find("output_tokens"); it != usage.end() && it->is_number_integer()) {
    result_.usage.output_tokens = it->get<std::int64_t>();
  }
  result_.usage.total_tokens = result_.usage.input_tokens + result_.usage.cache_read_tokens +
                               result_.usage.cache_write_tokens + result_.usage.output_tokens;
}

void AnthropicStreamParser::handle_sse(pi::sse::Event&& event) {
  if (done_) {
    return;
  }

  const Json chunk = Json::parse(event.data, nullptr, false);
  if (chunk.is_discarded()) {
    throw std::runtime_error("Anthropic 流: 无法解析 data 片段: " + event.data.substr(0, 200));
  }

  const std::string type = chunk.value("type", "");
  if (type.empty()) {
    return;
  }

  if (type == "error") {
    throw std::runtime_error("Anthropic 流返回错误: " + chunk.dump());
  }

  if (type == "message_start") {
    const auto it = chunk.find("message");
    if (it == chunk.end() || !it->is_object()) {
      return;
    }
    result_.response_id = it->value("id", "");
    result_.model = it->value("model", "");
    if (const auto usage = it->find("usage"); usage != it->end() && usage->is_object()) {
      parse_usage(*usage);
    }
    return;
  }

  if (type == "content_block_start") {
    const int index = chunk.value("index", 0);
    const auto block_it = chunk.find("content_block");
    if (block_it == chunk.end() || !block_it->is_object()) {
      return;
    }
    const std::string block_type = block_it->value("type", "");
    if (index < 0) {
      return;
    }
    if (static_cast<std::size_t>(index) >= block_types_.size()) {
      block_types_.resize(static_cast<std::size_t>(index) + 1);
    }
    block_types_[static_cast<std::size_t>(index)] = block_type;

    if (block_type == "thinking") {
      result_.thinking_signature = block_it->value("signature", "");
    } else if (block_type == "tool_use") {
      ToolCall call;
      call.index = index;
      call.id = block_it->value("id", "");
      call.name = block_it->value("name", "");
      tool_by_block_[index] = result_.tool_calls.size();
      result_.tool_calls.push_back(std::move(call));
    }
    return;
  }

  if (type == "content_block_delta") {
    const int index = chunk.value("index", 0);
    const auto delta_it = chunk.find("delta");
    if (delta_it == chunk.end() || !delta_it->is_object()) {
      return;
    }
    const std::string delta_type = delta_it->value("type", "");

    if (delta_type == "text_delta") {
      std::string piece = delta_it->value("text", "");
      if (!piece.empty()) {
        result_.text += piece;
        StreamEvent ev;
        ev.kind = StreamEvent::Kind::TextDelta;
        ev.text = std::move(piece);
        emit(ev);
      }
      return;
    }

    if (delta_type == "thinking_delta") {
      std::string piece = delta_it->value("thinking", "");
      if (!piece.empty()) {
        result_.thinking += piece;
        StreamEvent ev;
        ev.kind = StreamEvent::Kind::ThinkingDelta;
        ev.text = std::move(piece);
        emit(ev);
      }
      return;
    }

    if (delta_type == "signature_delta") {
      result_.thinking_signature += delta_it->value("signature", "");
      return;
    }

    if (delta_type == "input_json_delta") {
      const auto mapping = tool_by_block_.find(index);
      if (mapping == tool_by_block_.end()) {
        throw std::runtime_error("Anthropic 流: input_json_delta 找不到对应的 tool_use 块");
      }
      ToolCall& call = result_.tool_calls[mapping->second];
      std::string piece = delta_it->value("partial_json", "");
      call.arguments += piece;

      StreamEvent ev;
      ev.kind = StreamEvent::Kind::ToolCallDelta;
      ev.tool_index = index;
      ev.tool_id = call.id;
      ev.tool_name = call.name;
      ev.arguments_delta = std::move(piece);
      emit(ev);
    }
    return;
  }

  if (type == "message_delta") {
    if (const auto delta = chunk.find("delta"); delta != chunk.end() && delta->is_object()) {
      if (const auto reason = delta->find("stop_reason");
          reason != delta->end() && reason->is_string()) {
        result_.stop_reason = map_stop_reason(Api::AnthropicMessages, reason->get<std::string>());
      }
    }
    if (const auto usage = chunk.find("usage"); usage != chunk.end() && usage->is_object()) {
      parse_usage(*usage);
    }
    return;
  }

  if (type == "message_stop") {
    done_ = true;
  }
}

void AnthropicStreamParser::finish() {
  result_.api = "anthropic-messages";
  if (!done_) {
    throw ProviderError{ErrorKind::Network,
                        "Anthropic 流在 message_stop 之前中断，响应可能不完整"};
  }
  if (result_.stop_reason.empty()) {
    result_.stop_reason = result_.has_tool_calls() ? "toolUse" : "stop";
  }

  StreamEvent ev;
  ev.kind = StreamEvent::Kind::Stop;
  ev.stop_reason = result_.stop_reason;
  ev.usage = result_.usage;
  emit(ev);
}

namespace {

class AnthropicProvider final : public Provider {
public:
  explicit AnthropicProvider(Config config) : config_(std::move(config)) {}

  [[nodiscard]] Api api() const noexcept override { return Api::AnthropicMessages; }

  ChatResult chat(const ChatRequest& request, const EventCallback& on_event,
                  const std::atomic_bool* cancel) override {
    if (config_.api_key.empty()) {
      throw std::runtime_error("Anthropic provider: 缺少 api_key");
    }

    // 与 pi 一致：baseUrl 是服务根路径，Anthropic SDK 统一追加 /v1/messages。
    const std::string url = anthropic_messages_url(config_.base_url);

    const Json body = build_anthropic_body(config_, request);

    std::vector<std::string> headers{
        config_.bearer_auth ? "Authorization: Bearer " + config_.api_key
                            : "x-api-key: " + config_.api_key,
        "anthropic-version: 2023-06-01",
        "Content-Type: application/json",
        "Accept: text/event-stream",
    };
    append_session_affinity_headers(headers, config_.session_id,
                                    config_.send_session_affinity_headers,
                                    config_.session_affinity_format,
                                    SessionAffinityStyle::Anthropic);
    if (config_.oauth_identity) {
      const auto has_beta = std::any_of(
          config_.headers.begin(), config_.headers.end(), [](const std::string& header) {
            constexpr std::string_view kName = "anthropic-beta:";
            if (header.size() < kName.size()) {
              return false;
            }
            for (std::size_t i = 0; i < kName.size(); ++i) {
              if (std::tolower(static_cast<unsigned char>(header[i])) != kName[i]) {
                return false;
              }
            }
            return true;
          });
      if (!has_beta) {
        headers.emplace_back("anthropic-beta: claude-code-20250219,oauth-2025-04-20");
      }
      headers.emplace_back("user-agent: claude-cli/2.0.0 (external, cli)");
      headers.emplace_back("x-app: cli");
      headers.emplace_back("anthropic-dangerous-direct-browser-access: true");
    }
    headers.insert(headers.end(), config_.headers.begin(), config_.headers.end());

    for (int attempt = 0;; ++attempt) {
      AnthropicStreamParser parser(on_event);
      const HttpResponse response = post_json_stream(
          url, headers, body.dump(), [&parser](std::string_view bytes) { parser.feed(bytes); },
          config_.timeout_ms, cancel, config_.on_response);

      if (response.ok()) {
        parser.finish();
        ChatResult result = parser.result();
        result.provider = config_.provider;
        result.api = "anthropic-messages";
        if (result.model.empty()) {
          result.model = config_.model;
        }
        return result;
      }

      if (attempt < config_.max_retries && is_retryable_response(response)) {
        if (!sleep_with_cancel(retry_delay_ms(response, attempt, config_.max_retry_delay_ms),
                               cancel)) {
          throw ProviderError{ErrorKind::Aborted, "aborted"};
        }
        continue;
      }
      throw_http_error(response);
    }
  }

private:
  Config config_;
};

} // namespace

std::unique_ptr<Provider> make_anthropic_provider(Config config) {
  return std::make_unique<AnthropicProvider>(std::move(config));
}

} // namespace pi::provider
