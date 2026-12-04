#include "provider/google.hpp"
#include "base/json.hpp"

#include "provider/retry.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace pi::provider {

namespace {

using Json = provider::Json;

Json sanitize_schema(Json schema) {
  if (schema.is_object()) {
    for (const char* key :
         {"$schema", "$id", "$comment", "additionalProperties", "strict", "examples"}) {
      schema.erase(key);
    }
    for (auto& [key, value] : schema.items()) {
      (void)key;
      value = sanitize_schema(std::move(value));
    }
  } else if (schema.is_array()) {
    for (auto& item : schema) {
      item = sanitize_schema(std::move(item));
    }
  }
  return schema;
}

Json text_part(const std::string& text) {
  return Json{{"text", text}};
}

Json build_parts(const Json& content, bool assistant, bool gemini3) {
  Json parts = Json::array();
  if (!content.is_array()) {
    return parts;
  }
  for (const auto& block : content) {
    if (!block.is_object()) {
      continue;
    }
    const std::string type = block.value("type", "");
    if (type == "text") {
      const std::string text = block.value("text", "");
      if (!text.empty()) {
        Json part = text_part(text);
        if (block.contains("textSignature") && block["textSignature"].is_string()) {
          part["thoughtSignature"] = block["textSignature"];
        }
        parts.push_back(std::move(part));
      }
    } else if (type == "thinking" && assistant) {
      const std::string text = block.value("thinking", "");
      if (!text.empty()) {
        Json part = Json{{"text", text}, {"thought", true}};
        if (const auto sig = block.find("thinkingSignature");
            sig != block.end() && sig->is_string()) {
          part["thoughtSignature"] = *sig;
        }
        parts.push_back(std::move(part));
      }
    } else if (type == "image" && !assistant) {
      parts.push_back(Json{{"inlineData", Json{{"mimeType", block.value("mimeType", "image/png")},
                                               {"data", block.value("data", "")}}}});
    } else if (type == "toolCall" && assistant) {
      Json args = block.value("arguments", Json::object());
      if (!args.is_object()) {
        args = Json::parse(R"({})");
      }
      Json part =
          Json{{"functionCall", Json{{"name", block.value("name", "")}, {"args", std::move(args)}}}};
      if (gemini3) {
        const std::string id = block.value("id", "");
        if (!id.empty()) {
          part["functionCall"]["id"] = id;
        }
      }
      if (const auto sig = block.find("thoughtSignature");
          sig != block.end() && sig->is_string()) {
        part["thoughtSignature"] = *sig;
      }
      parts.push_back(std::move(part));
    }
  }
  return parts;
}

std::string message_text(const Json& content) {
  if (content.is_string()) {
    return content.get<std::string>();
  }
  std::string text;
  if (content.is_array()) {
    for (const auto& block : content) {
      if (block.is_object() && block.value("type", "") == "text") {
        text += block.value("text", "");
      }
    }
  }
  return text;
}

std::string trim_trailing_slash(std::string url) {
  while (!url.empty() && url.back() == '/') {
    url.pop_back();
  }
  return url;
}

std::string map_finish_reason(const std::string& reason) {
  if (reason == "STOP") {
    return "stop";
  }
  if (reason == "MAX_TOKENS") {
    return "length";
  }
  if (reason == "SAFETY" || reason == "RECITATION" || reason == "PROHIBITED_CONTENT" ||
      reason == "SPII" || reason == "BLOCKLIST" || reason == "MALFORMED_FUNCTION_CALL") {
    return "error";
  }
  return reason.empty() ? "stop" : reason;
}

} // namespace

std::string google_stream_url(std::string_view base_url, std::string_view model) {
  std::string base = trim_trailing_slash(std::string{base_url});
  if (base.empty()) {
    base = "https://generativelanguage.googleapis.com";
  }
  // 目录里的 baseUrl 可能已带 /v1beta（与 pi 一致），这里统一去掉再拼接。
  if (base.ends_with("/v1beta")) {
    base.resize(base.size() - std::string_view{"/v1beta"}.size());
  }
  return base + "/v1beta/models/" + std::string{model} + ":streamGenerateContent?alt=sse";
}

Json build_google_body(const Config& config, const ChatRequest& request) {
  Json body = Json::object();
  if (!request.system.empty()) {
    body["systemInstruction"] = Json{{"parts", Json::array({text_part(request.system)})}};
  }

  Json contents = Json::array();
  for (const auto& message : request.messages) {
    if (!message.is_object()) {
      continue;
    }
    const std::string role = message.value("role", "");
    const auto content = message.find("content");
    if (content == message.end()) {
      continue;
    }
    if (role == "toolResult") {
      std::string result = message_text(*content);
      Json media_parts = Json::array();
      if (content->is_array()) {
        for (const auto& block : *content) {
          if (block.value("type", "") == "image") {
            if (config.supports_strict_mode) {
              // Gemini 3+：函数响应支持直接回传图片。
              media_parts.push_back(
                  Json{{"inlineData", Json{{"mimeType", block.value("mimeType", "image/png")},
                                           {"data", block.value("data", "")}}}});
            } else {
              result += "\n[image: " + block.value("mimeType", std::string{"image/png"}) + "]";
            }
          }
        }
      }
      const bool is_error = message.value("isError", false);
      Json part =
          Json{{"functionResponse",
                Json{{"name", message.value("toolName", "")},
                     {"response", is_error ? Json{{"error", result}} : Json{{"output", result}}}}}};
      if (config.supports_strict_mode) {
        const std::string call_id = message.value("toolCallId", "");
        if (!call_id.empty()) {
          part["functionResponse"]["id"] = call_id;
        }
        if (!media_parts.empty()) {
          part["functionResponse"]["parts"] = std::move(media_parts);
        }
      }
      if (!contents.empty() && contents.back().value("role", "") == "user" &&
          contents.back()["parts"].is_array() && !contents.back()["parts"].empty() &&
          contents.back()["parts"][0].contains("functionResponse")) {
        contents.back()["parts"].push_back(std::move(part));
      } else {
        contents.push_back(Json{{"role", "user"}, {"parts", Json::array({std::move(part)})}});
      }
      continue;
    }
    if (role != "user" && role != "assistant") {
      continue;
    }
    Json parts = build_parts(*content, role == "assistant", config.supports_strict_mode);
    if (parts.empty()) {
      continue;
    }
    contents.push_back(
        Json{{"role", role == "assistant" ? "model" : "user"}, {"parts", std::move(parts)}});
  }
  body["contents"] = std::move(contents);

  if (!request.tools.empty()) {
    Json declarations = Json::array();
    for (const auto& tool : request.tools) {
      declarations.push_back(Json{{"name", tool.name},
                                  {"description", tool.description},
                                  {"parameters", sanitize_schema(tool.parameters)}});
    }
    body["tools"] = Json::array({Json{{"functionDeclarations", std::move(declarations)}}});
    if (config.supports_strict_mode) {
      // Gemini 3+：VALIDATED 让服务端按函数声明校验参数。
      body["toolConfig"] = Json{{"functionCallingConfig", Json{{"mode", "VALIDATED"}}}};
    }
  }

  Json generation = Json::object();
  if (request.max_tokens > 0) {
    generation["maxOutputTokens"] = request.max_tokens;
  }
  if (request.temperature) {
    generation["temperature"] = *request.temperature;
  }
  if (request.reasoning_model) {
    if (request.thinking) {
      std::string level = "HIGH";
      if (request.thinking_level == "minimal") {
        level = "MINIMAL";
      } else if (request.thinking_level == "low") {
        level = "LOW";
      } else if (request.thinking_level == "medium") {
        level = "MEDIUM";
      }
      generation["thinkingConfig"] =
          Json{{"includeThoughts", true}, {"thinkingLevel", level}};
    } else {
      generation["thinkingConfig"] = Json{{"thinkingBudget", 0}};
    }
  }
  if (!generation.empty()) {
    body["generationConfig"] = std::move(generation);
  }

  body["model"] = config.model;
  enforce_request_limit(body, config);
  return body;
}

GoogleStreamParser::GoogleStreamParser(EventCallback on_event) : on_event_(std::move(on_event)) {
  result_.api = "google-generative-ai";
}

void GoogleStreamParser::emit(const StreamEvent& event) {
  if (on_event_) {
    on_event_(event);
  }
}

void GoogleStreamParser::parse_usage(const Json& usage) {
  if (!usage.is_object()) {
    return;
  }
  // promptTokenCount 含缓存命中；与 pi 一致，input 只保留未缓存部分。
  const auto prompt = usage.value("promptTokenCount", std::int64_t{0});
  const auto cached = usage.value("cachedContentTokenCount", std::int64_t{0});
  const auto thoughts = usage.value("thoughtsTokenCount", std::int64_t{0});
  result_.usage.input_tokens = std::max<std::int64_t>(0, prompt - cached);
  result_.usage.cache_read_tokens = cached;
  // Gemini 的 candidatesTokenCount 不含 thoughts；计费时 thinking 按 output 计价。
  result_.usage.output_tokens =
      usage.value("candidatesTokenCount", std::int64_t{0}) + thoughts;
  result_.usage.reasoning_tokens = thoughts;
  result_.usage.total_tokens = usage.value("totalTokenCount", std::int64_t{0});
  if (result_.usage.total_tokens == 0) {
    result_.usage.total_tokens =
        result_.usage.input_tokens + result_.usage.cache_read_tokens + result_.usage.output_tokens;
  }
}

void GoogleStreamParser::handle_sse(pi::sse::Event&& event) {
  if (event.data.empty() || event.data == "[DONE]") {
    return;
  }
  Json chunk;
  try {
    chunk = Json::parse(event.data);
  } catch (const std::exception&) {
    return;
  }

  if (const auto feedback = chunk.find("promptFeedback");
      feedback != chunk.end() && feedback->is_object()) {
    const std::string blocked = feedback->value("blockReason", "");
    if (!blocked.empty()) {
      error_ = "Gemini 请求被拒绝: " + blocked;
      result_.stop_reason = "error";
      // blockReason 是终态：后续可能没有 finishReason，不能让 finish()
      // 把它误报成“流中断”而丢掉真实原因。
      finished_ = true;
    }
  }

  if (const auto usage = chunk.find("usageMetadata"); usage != chunk.end()) {
    parse_usage(*usage);
  }

  const auto candidates = chunk.find("candidates");
  if (candidates == chunk.end() || !candidates->is_array() || candidates->empty()) {
    return;
  }
  const Json& candidate = candidates->front();
  if (const auto content = candidate.find("content"); content != candidate.end()) {
    const auto parts = content->find("parts");
    if (parts != content->end() && parts->is_array()) {
      for (const auto& part : *parts) {
        if (!part.is_object()) {
          continue;
        }
        if (const auto text = part.find("text"); text != part.end() && text->is_string()) {
          const bool thought = part.value("thought", false);
          StreamEvent delta;
          delta.kind = thought ? StreamEvent::Kind::ThinkingDelta : StreamEvent::Kind::TextDelta;
          delta.text = text->get<std::string>();
          if (thought) {
            result_.thinking += delta.text;
            if (const auto sig = part.find("thoughtSignature");
                sig != part.end() && sig->is_string()) {
              result_.thinking_signature = sig->get<std::string>();
            }
          } else {
            result_.text += delta.text;
            if (const auto sig = part.find("thoughtSignature");
                sig != part.end() && sig->is_string()) {
              result_.text_signature = sig->get<std::string>();
            }
          }
          emit(delta);
        }
        if (const auto call = part.find("functionCall"); call != part.end() && call->is_object()) {
          ToolCall tool;
          tool.index = tool_calls_++;
          tool.name = call->value("name", "");
          const auto args = call->find("args");
          tool.arguments = args != call->end() ? dump_json(*args) : "{}";
          tool.id = call->value("id", "call_google_" + std::to_string(tool.index));
          if (const auto sig = part.find("thoughtSignature");
              sig != part.end() && sig->is_string()) {
            tool.thought_signature = sig->get<std::string>();
          }
          result_.tool_calls.push_back(tool);

          StreamEvent delta;
          delta.kind = StreamEvent::Kind::ToolCallDelta;
          delta.tool_index = tool.index;
          delta.tool_id = tool.id;
          delta.tool_name = tool.name;
          delta.arguments_delta = tool.arguments;
          emit(delta);
        }
      }
    }
  }

  const std::string finish = candidate.value("finishReason", "");
  if (!finish.empty()) {
    finished_ = true;
    result_.stop_reason = map_finish_reason(finish);
  }
}

void GoogleStreamParser::feed(std::string_view bytes) {
  sse_.feed(bytes, [this](pi::sse::Event&& event) { handle_sse(std::move(event)); });
}

void GoogleStreamParser::finish() {
  if (!finished_) {
    throw ProviderError{ErrorKind::Network,
                        "Gemini 流在 finishReason 之前中断，响应可能不完整", 0, std::nullopt, false};
  }
  if (result_.stop_reason.empty()) {
    result_.stop_reason = result_.has_tool_calls() ? "toolUse" : "stop";
  }
  if (result_.has_tool_calls() && result_.stop_reason == "stop") {
    result_.stop_reason = "toolUse";
  }

  StreamEvent event;
  event.kind = StreamEvent::Kind::Stop;
  event.stop_reason = result_.stop_reason;
  event.usage = result_.usage;
  emit(event);
}

namespace {

class GoogleProvider final : public Provider {
public:
  explicit GoogleProvider(Config config) : config_(std::move(config)) {}

  [[nodiscard]] Api api() const noexcept override { return Api::GoogleGenerativeAi; }

  ChatResult chat(const ChatRequest& request, const EventCallback& on_event,
                  const std::atomic_bool* cancel) override {
    if (config_.api_key.empty()) {
      throw std::runtime_error("Google provider: 缺少 api_key");
    }

    const std::string url = google_stream_url(config_.base_url, config_.model);
    const Json body = build_google_body(config_, request);

    std::vector<std::string> headers{
        "x-goog-api-key: " + config_.api_key,
        "Content-Type: application/json",
        "Accept: text/event-stream",
    };

    headers.insert(headers.end(), request.extra_headers.begin(), request.extra_headers.end());
    for (int attempt = 0;; ++attempt) {
      GoogleStreamParser parser(on_event);
      const HttpResponse response = post_json_stream(
          url, headers, dump_json(body), [&parser](std::string_view bytes) { parser.feed(bytes); },
          config_.timeout_ms, cancel, config_.on_response);

      if (response.ok()) {
        parser.finish();
        if (!parser.error().empty()) {
          throw ProviderError{ErrorKind::BadRequest, parser.error()};
        }
        ChatResult result = parser.result();
        result.provider = config_.provider;
        result.api = "google-generative-ai";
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

std::unique_ptr<Provider> make_google_provider(Config config) {
  return std::make_unique<GoogleProvider>(std::move(config));
}

} // namespace pi::provider
