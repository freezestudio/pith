#include "provider/openai.hpp"
#include "base/json.hpp"

#include "provider/retry.hpp"

#include "provider/http.hpp"

#include <stdexcept>
#include <string>
#include <utility>

namespace pi::provider {

namespace {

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

std::string blocks_thinking(const Json& content) {
  if (!content.is_array()) {
    return {};
  }
  std::string out;
  for (const auto& block : content) {
    if (block.value("type", "") == "thinking") {
      out += block.value("thinking", "");
    }
  }
  return out;
}

bool has_image(const Json& content) {
  if (!content.is_array()) {
    return false;
  }
  for (const auto& block : content) {
    if (block.value("type", "") == "image") {
      return true;
    }
  }
  return false;
}

Json tool_calls_of(const Json& content) {
  Json calls = Json::array();
  if (!content.is_array()) {
    return calls;
  }
  for (const auto& block : content) {
    if (block.value("type", "") != "toolCall") {
      continue;
    }
    Json call = Json::object();
    call["id"] = block.value("id", "");
    call["type"] = "function";
    Json function = Json::object();
    function["name"] = block.value("name", "");
    const auto it = block.find("arguments");
    if (it != block.end() && it->is_string()) {
      function["arguments"] = it->get<std::string>();
    } else if (it != block.end()) {
      function["arguments"] = dump_json(*it);
    } else {
      function["arguments"] = "{}";
    }
    call["function"] = std::move(function);
    calls.push_back(std::move(call));
  }
  return calls;
}

// 失败/中止的轮次可能留下 content 为空的 assistant 消息。部分 provider 会以
// "content or tool_calls must be set" 拒绝回放，因此发送前跳过这类消息。
bool is_empty_assistant(const Json& message) {
  if (message.value("role", "") != "assistant") {
    return false;
  }
  const auto content = message.find("content");
  if (content == message.end() || content->is_null()) {
    return true;
  }
  if (content->is_string()) {
    return content->get<std::string>().empty();
  }
  if (!content->is_array()) {
    return true;
  }
  for (const auto& block : *content) {
    if (!block.is_object()) {
      continue;
    }
    const std::string type = block.value("type", "");
    if (type == "toolCall") {
      return false;
    }
    if (type == "text" && !block.value("text", "").empty()) {
      return false;
    }
    if (type == "thinking" && !block.value("thinking", "").empty()) {
      return false;
    }
  }
  return true;
}

} // namespace

Json to_openai_message(const Json& pi_message, bool requires_reasoning_content) {
  const std::string role = pi_message.value("role", "");
  const Json content = pi_message.value("content", Json::array());

  Json out = Json::object();

  if (role == "assistant") {
    out["role"] = "assistant";
    const std::string text = blocks_text(content);
    out["content"] = text.empty() ? Json(nullptr) : Json(text);

    const std::string thinking = blocks_thinking(content);
    if (!thinking.empty() || requires_reasoning_content) {
      out["reasoning_content"] = thinking;
    }

    Json calls = tool_calls_of(content);
    if (!calls.empty()) {
      out["tool_calls"] = std::move(calls);
    }
    return out;
  }

  if (role == "toolResult") {
    out["role"] = "tool";
    out["tool_call_id"] = pi_message.value("toolCallId", "");
    std::string text = blocks_text(content);
    if (content.is_array()) {
      for (const auto& block : content) {
        if (block.value("type", "") == "image") {
          text += "\n[image: " + block.value("mimeType", std::string{"image/png"}) + "]";
        }
      }
    }
    out["content"] = std::move(text);
    return out;
  }

  out["role"] = role.empty() ? "user" : role;
  if (!has_image(content)) {
    out["content"] = blocks_text(content);
    return out;
  }

  Json parts = Json::array();
  for (const auto& block : content) {
    const std::string type = block.value("type", "");
    if (type == "text") {
      parts.push_back(Json{{"type", "text"}, {"text", block.value("text", "")}});
    } else if (type == "image") {
      const std::string mime = block.value("mimeType", "image/png");
      const std::string data = block.value("data", "");
      parts.push_back(Json{{"type", "image_url"},
                           {"image_url", Json{{"url", "data:" + mime + ";base64," + data}}}});
    }
  }
  out["content"] = std::move(parts);
  return out;
}

Json build_openai_body(const Config& config, const ChatRequest& request) {
  Json messages = Json::array();
  if (!request.system.empty()) {
    const char* role = config.supports_developer_role ? "developer" : "system";
    messages.push_back(Json{{"role", role}, {"content", request.system}});
  }
  for (const auto& message : request.messages) {
    if (is_empty_assistant(message)) {
      continue;
    }
    messages.push_back(to_openai_message(message, config.requires_reasoning_content));
  }

  Json body = Json::object();
  body["model"] = config.model;
  body["messages"] = std::move(messages);
  body["stream"] = true;
  if (config.supports_usage_in_streaming) {
    body["stream_options"] = Json{{"include_usage", true}};
  }
  if (config.supports_store) {
    body["store"] = false;
  }
  const std::string prompt_mode =
      config.prompt_cache_key_mode.empty() ? "auto" : config.prompt_cache_key_mode;
  const bool supports_prompt_cache_key =
      prompt_mode == "enabled" ||
      (prompt_mode == "auto" &&
       (config.base_url.find("api.openai.com") != std::string::npos ||
        (request.cache_retention == CacheRetention::Long &&
         config.supports_long_cache_retention)));
  if (request.cache_retention != CacheRetention::None && supports_prompt_cache_key &&
      !config.session_id.empty()) {
    body["prompt_cache_key"] = clamp_prompt_cache_key(config.session_id);
  }
  if (request.cache_retention == CacheRetention::Long && config.supports_long_cache_retention) {
    body["prompt_cache_retention"] = "24h";
  }

  const bool effort_allowed = config.supports_reasoning_effort;
  const std::string& effort = request.effort;
  const auto format = config.thinking_format;
  if (format == "openrouter") {
    body["reasoning"] =
        Json{{"effort", request.thinking ? (effort.empty() ? "medium" : effort)
                                         : std::string{"none"}}};
  } else if (format == "zai") {
    body["thinking"] = request.thinking
                           ? Json{{"type", "enabled"}, {"clear_thinking", false}}
                           : Json{{"type", "disabled"}};
    if (request.thinking && !effort.empty() && effort_allowed) {
      body["reasoning_effort"] = effort;
    }
  } else if (format == "qwen") {
    body["enable_thinking"] = request.thinking;
    if (request.thinking && !effort.empty() && effort_allowed) {
      body["reasoning_effort"] = effort;
    }
  } else if (format == "together") {
    body["reasoning"] = Json{{"enabled", request.thinking}};
    if (request.thinking && !effort.empty() && effort_allowed) {
      body["reasoning_effort"] = effort;
    }
  } else if (format == "ant-ling") {
    // 仅 thinking 时发送 reasoning.effort；关闭时不发字段。
    if (request.thinking && !effort.empty() && effort_allowed) {
      body["reasoning"] = Json{{"effort", effort}};
    }
  } else if (format == "string-thinking") {
    body["thinking"] = request.thinking ? (effort.empty() ? "high" : effort) : "none";
  } else if (format == "openai") {
    if (request.thinking && !effort.empty() && effort_allowed) {
      body["reasoning_effort"] = effort;
    }
  } else {
    // deepseek / 空格式：thinking 对象 + 可选 reasoning_effort。
    body["thinking"] = Json{{"type", request.thinking ? "enabled" : "disabled"}};
    if (request.thinking && !effort.empty() && effort_allowed) {
      body["reasoning_effort"] = effort;
    }
  }
  if (request.max_tokens > 0) {
    body[config.max_tokens_field.empty() ? "max_tokens" : config.max_tokens_field] =
        request.max_tokens;
  }
  if (request.temperature.has_value()) {
    body["temperature"] = *request.temperature;
  }

  if (!request.tools.empty()) {
    Json tools = Json::array();
    for (const auto& tool : request.tools) {
      Json function = Json::object();
      function["name"] = tool.name;
      function["description"] = tool.description;
      function["parameters"] = tool.parameters;
      if (config.supports_strict_mode) {
        function["strict"] = false;
      }
      tools.push_back(Json{{"type", "function"}, {"function", std::move(function)}});
    }
    body["tools"] = std::move(tools);
  }

  apply_sampling_params(body, config, request);
  enforce_request_limit(body, config);
  return body;
}

OpenAiStreamParser::OpenAiStreamParser(EventCallback on_event) : on_event_(std::move(on_event)) {}

void OpenAiStreamParser::feed(std::string_view bytes) {
  sse_.feed(bytes, [this](pi::sse::Event&& event) { handle_sse(std::move(event)); });
}

void OpenAiStreamParser::emit(const StreamEvent& event) {
  if (on_event_) {
    on_event_(event);
  }
}

void OpenAiStreamParser::parse_usage(const Json& usage) {
  const auto prompt = usage.value("prompt_tokens", std::int64_t{0});
  const auto completion = usage.value("completion_tokens", std::int64_t{0});

  std::int64_t cached = usage.value("prompt_cache_hit_tokens", std::int64_t{0});
  std::int64_t cache_write = 0;
  if (const auto it = usage.find("prompt_tokens_details"); it != usage.end() && it->is_object()) {
    cached = it->value("cached_tokens", cached);
    cache_write = it->value("cache_write_tokens", std::int64_t{0});
  }

  std::int64_t reasoning = 0;
  if (const auto it = usage.find("completion_tokens_details");
      it != usage.end() && it->is_object()) {
    reasoning = it->value("reasoning_tokens", std::int64_t{0});
  }

  result_.usage.input_tokens = std::max<std::int64_t>(0, prompt - cached - cache_write);
  result_.usage.output_tokens = completion;
  result_.usage.cache_read_tokens = cached;
  result_.usage.cache_write_tokens = cache_write;
  result_.usage.reasoning_tokens = reasoning;
  result_.usage.total_tokens =
      usage.value("total_tokens", result_.usage.input_tokens + cached + completion);
}

void OpenAiStreamParser::handle_sse(pi::sse::Event&& event) {
  if (done_) {
    return;
  }
  if (event.is_done()) {
    done_ = true;
    return;
  }

  const Json chunk = Json::parse(event.data, nullptr, false);
  if (chunk.is_discarded()) {
    throw std::runtime_error("OpenAI 流: 无法解析 data 片段: " + event.data.substr(0, 200));
  }

  if (const auto it = chunk.find("error"); it != chunk.end()) {
    throw std::runtime_error("OpenAI 流返回错误: " + dump_json(*it));
  }

  if (const auto it = chunk.find("id"); it != chunk.end() && it->is_string()) {
    result_.response_id = it->get<std::string>();
  }
  if (const auto it = chunk.find("model"); it != chunk.end() && it->is_string()) {
    result_.model = it->get<std::string>();
  }
  if (const auto it = chunk.find("usage"); it != chunk.end() && it->is_object()) {
    parse_usage(*it);
  }

  const auto choices_it = chunk.find("choices");
  if (choices_it == chunk.end() || !choices_it->is_array() || choices_it->empty()) {
    return;
  }
  const Json& choice = (*choices_it)[0];

  if (const auto finish = choice.find("finish_reason");
      finish != choice.end() && finish->is_string()) {
    result_.stop_reason = map_stop_reason(Api::OpenAiCompletions, finish->get<std::string>());
  }

  const auto delta_it = choice.find("delta");
  if (delta_it == choice.end() || !delta_it->is_object()) {
    return;
  }
  const Json& delta = *delta_it;

  if (const auto it = delta.find("content"); it != delta.end() && it->is_string()) {
    std::string piece = it->get<std::string>();
    if (!piece.empty()) {
      result_.text += piece;
      StreamEvent ev;
      ev.kind = StreamEvent::Kind::TextDelta;
      ev.text = std::move(piece);
      emit(ev);
    }
  }

  // 不同 OpenAI 兼容端点使用 reasoning_content / reasoning / reasoning_text；
  // 每个 chunk 只取第一个非空字段，避免 chutes 这类同时返回两份的端点重复。
  for (const char* field : {"reasoning_content", "reasoning", "reasoning_text"}) {
    const auto it = delta.find(field);
    if (it == delta.end() || !it->is_string()) {
      continue;
    }
    std::string piece = it->get<std::string>();
    if (piece.empty()) {
      continue;
    }
    result_.thinking += piece;
    StreamEvent ev;
    ev.kind = StreamEvent::Kind::ThinkingDelta;
    ev.text = std::move(piece);
    emit(ev);
    break;
  }

  const auto calls_it = delta.find("tool_calls");
  if (calls_it == delta.end() || !calls_it->is_array()) {
    return;
  }

  for (const auto& delta_call : *calls_it) {
    const int index = delta_call.value("index", 0);
    if (index < 0) {
      continue;
    }
    if (static_cast<std::size_t>(index) >= result_.tool_calls.size()) {
      result_.tool_calls.resize(static_cast<std::size_t>(index) + 1);
    }
    ToolCall& call = result_.tool_calls[static_cast<std::size_t>(index)];
    call.index = index;

    if (const auto it = delta_call.find("id"); it != delta_call.end() && it->is_string()) {
      call.id = it->get<std::string>();
    }

    std::string arguments_delta;
    if (const auto fn = delta_call.find("function"); fn != delta_call.end() && fn->is_object()) {
      if (const auto it = fn->find("name"); it != fn->end() && it->is_string()) {
        call.name = it->get<std::string>();
      }
      if (const auto it = fn->find("arguments"); it != fn->end() && it->is_string()) {
        arguments_delta = it->get<std::string>();
        call.arguments += arguments_delta;
      }
    }

    StreamEvent ev;
    ev.kind = StreamEvent::Kind::ToolCallDelta;
    ev.tool_index = index;
    ev.tool_id = call.id;
    ev.tool_name = call.name;
    ev.arguments_delta = std::move(arguments_delta);
    emit(ev);
  }
}

void OpenAiStreamParser::finish() {
  result_.api = "openai-completions";
  if (!done_ && result_.stop_reason.empty()) {
    throw ProviderError{ErrorKind::Network,
                        "OpenAI 流在 finish_reason/[DONE] 之前中断，响应可能不完整", 0, std::nullopt, false};
  }

  // 工具 index 跳变时可能留下空槽位，剔除。
  std::erase_if(result_.tool_calls, [](const ToolCall& call) {
    return call.id.empty() && call.name.empty() && call.arguments.empty();
  });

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

class OpenAiProvider final : public Provider {
public:
  explicit OpenAiProvider(Config config) : config_(std::move(config)) {}

  [[nodiscard]] Api api() const noexcept override { return Api::OpenAiCompletions; }

  ChatResult chat(const ChatRequest& request, const EventCallback& on_event,
                  const std::atomic_bool* cancel) override {
    if (config_.api_key.empty()) {
      throw std::runtime_error("OpenAI provider: 缺少 api_key");
    }

    std::string url = config_.base_url;
    while (!url.empty() && url.back() == '/') {
      url.pop_back();
    }
    url += "/chat/completions";

    const Json body = build_openai_body(config_, request);

    std::vector<std::string> headers{
        "Authorization: Bearer " + config_.api_key,
        "Content-Type: application/json",
        "Accept: text/event-stream",
    };
    append_session_affinity_headers(headers, config_.session_id,
                                    config_.send_session_affinity_headers,
                                    config_.session_affinity_format,
                                    SessionAffinityStyle::OpenAiChat);
    headers.insert(headers.end(), config_.headers.begin(), config_.headers.end());
    headers.insert(headers.end(), request.extra_headers.begin(), request.extra_headers.end());

    for (int attempt = 0;; ++attempt) {
      OpenAiStreamParser parser(on_event);
      const HttpResponse response = post_json_stream(
          url, headers, dump_json(body), [&parser](std::string_view bytes) { parser.feed(bytes); },
          config_.timeout_ms, cancel, config_.on_response);

      if (response.ok()) {
        parser.finish();
        ChatResult result = parser.result();
        result.provider = config_.provider;
        result.api = "openai-completions";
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
      throw_http_error(response, &parser.result());
    }
  }

private:
  Config config_;
};

} // namespace

std::unique_ptr<Provider> make_openai_provider(Config config) {
  return std::make_unique<OpenAiProvider>(std::move(config));
}

} // namespace pi::provider
