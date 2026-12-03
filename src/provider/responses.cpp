#include "provider/responses.hpp"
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

std::string content_text(const Json& content) {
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

std::string reasoning_effort(const std::string& effort) {
  if (effort == "max" || effort == "xhigh") {
    return "high";
  }
  if (effort == "minimal" || effort == "low" || effort == "medium" || effort == "high") {
    return effort;
  }
  return "medium";
}

} // namespace

Json build_responses_body(const Config& config, const ChatRequest& request) {
  Json body = Json::object();
  body["model"] = config.model;
  body["stream"] = true;
  body["store"] = false;
  const std::string prompt_mode =
      config.prompt_cache_key_mode.empty() ? "auto" : config.prompt_cache_key_mode;
  if (request.cache_retention != CacheRetention::None && prompt_mode != "disabled" &&
      !config.session_id.empty()) {
    body["prompt_cache_key"] = clamp_prompt_cache_key(config.session_id);
  }
  if (request.cache_retention == CacheRetention::Long && config.supports_long_cache_retention) {
    body["prompt_cache_retention"] = "24h";
  }
  if (!request.system.empty()) {
    body["instructions"] = request.system;
  }

  Json input = Json::array();
  for (const auto& message : request.messages) {
    if (!message.is_object()) {
      continue;
    }
    const std::string role = message.value("role", "");
    const auto content = message.find("content");
    if (role == "toolResult") {
      Json item = Json::object();
      item["type"] = "function_call_output";
      item["call_id"] = message.value("toolCallId", "");
      std::string output = content == message.end() ? std::string{} : content_text(*content);
      if (content != message.end() && content->is_array()) {
        for (const auto& block : *content) {
          if (block.value("type", "") == "image") {
            output += "\n[image: " + block.value("mimeType", std::string{"image/png"}) + "]";
          }
        }
      }
      item["output"] = std::move(output);
      input.push_back(std::move(item));
      continue;
    }
    if (role != "user" && role != "assistant") {
      continue;
    }
    if (content == message.end()) {
      continue;
    }

    if (role == "user") {
      Json parts = Json::array();
      if (content->is_string()) {
        parts.push_back(Json{{"type", "input_text"}, {"text", content->get<std::string>()}});
      } else if (content->is_array()) {
        for (const auto& block : *content) {
          if (!block.is_object()) {
            continue;
          }
          const std::string type = block.value("type", "");
          if (type == "text") {
            parts.push_back(Json{{"type", "input_text"}, {"text", block.value("text", "")}});
          } else if (type == "image") {
            parts.push_back(Json{{"type", "input_image"},
                                 {"image_url", "data:" + block.value("mimeType", "image/png") +
                                                   ";base64," + block.value("data", "")}});
          }
        }
      }
      if (!parts.empty()) {
        input.push_back(Json{{"role", "user"}, {"content", std::move(parts)}});
      }
      continue;
    }

    Json text_parts = Json::array();
    std::vector<Json> tool_items;
    if (content->is_array()) {
      for (const auto& block : *content) {
        if (!block.is_object()) {
          continue;
        }
        const std::string type = block.value("type", "");
        if (type == "text") {
          text_parts.push_back(Json{{"type", "output_text"}, {"text", block.value("text", "")}});
        } else if (type == "toolCall") {
          Json item = Json::object();
          item["type"] = "function_call";
          item["call_id"] = block.value("id", "");
          item["name"] = block.value("name", "");
          const auto arguments = block.find("arguments");
          item["arguments"] = arguments != block.end() ? dump_json(*arguments) : "{}";
          tool_items.push_back(std::move(item));
        }
      }
    }
    if (!text_parts.empty()) {
      input.push_back(Json{{"role", "assistant"}, {"content", std::move(text_parts)}});
    }
    for (auto& item : tool_items) {
      input.push_back(std::move(item));
    }
  }
  body["input"] = std::move(input);

  if (!request.tools.empty()) {
    Json tools = Json::array();
    for (const auto& tool : request.tools) {
      Json item{{"type", "function"},
                {"name", tool.name},
                {"description", tool.description},
                {"parameters", tool.parameters}};
      if (config.supports_strict_mode) {
        item["strict"] = false;
      }
      tools.push_back(std::move(item));
    }
    body["tools"] = std::move(tools);
  }

  if (request.max_tokens > 0) {
    body["max_output_tokens"] = std::max<std::int64_t>(request.max_tokens, 16);
  }
  if (request.temperature) {
    body["temperature"] = *request.temperature;
  }
  if (request.thinking && !request.effort.empty()) {
    body["reasoning"] = Json{{"effort", reasoning_effort(request.effort)}};
  }
  apply_sampling_params(body, config, request);
  enforce_request_limit(body, config);
  return body;
}

ResponsesStreamParser::ResponsesStreamParser(EventCallback on_event)
    : on_event_(std::move(on_event)) {
  result_.api = "openai-responses";
}

void ResponsesStreamParser::emit(const StreamEvent& event) {
  if (on_event_) {
    on_event_(event);
  }
}

void ResponsesStreamParser::apply_usage(const Json& response) {
  const auto usage = response.find("usage");
  if (usage == response.end() || !usage->is_object()) {
    return;
  }
  const auto input = usage->value("input_tokens", std::int64_t{0});
  result_.usage.output_tokens = usage->value("output_tokens", std::int64_t{0});
  result_.usage.total_tokens = usage->value("total_tokens", std::int64_t{0});
  if (const auto details = usage->find("input_tokens_details");
      details != usage->end() && details->is_object()) {
    result_.usage.cache_read_tokens = details->value("cached_tokens", std::int64_t{0});
  }
  // input_tokens 含缓存命中；与 pi 对齐，input 只保留未缓存部分。
  result_.usage.input_tokens = std::max(std::int64_t{0}, input - result_.usage.cache_read_tokens);
  if (const auto details = usage->find("output_tokens_details");
      details != usage->end() && details->is_object()) {
    result_.usage.reasoning_tokens = details->value("reasoning_tokens", std::int64_t{0});
  }
  if (result_.usage.total_tokens == 0) {
    result_.usage.total_tokens =
        result_.usage.input_tokens + result_.usage.cache_read_tokens + result_.usage.output_tokens;
  }
}

ToolCall& ResponsesStreamParser::tool_for_item(const std::string& item_id) {
  const auto it = tool_index_.find(item_id);
  if (it != tool_index_.end()) {
    return result_.tool_calls[it->second];
  }
  const std::size_t index = result_.tool_calls.size();
  tool_index_[item_id] = index;
  ToolCall call;
  call.index = next_tool_index_++;
  result_.tool_calls.push_back(std::move(call));
  return result_.tool_calls.back();
}

void ResponsesStreamParser::handle_sse(pi::sse::Event&& event) {
  if (event.data.empty() || event.data == "[DONE]") {
    return;
  }
  Json chunk;
  try {
    chunk = Json::parse(event.data);
  } catch (const std::exception&) {
    return;
  }
  const std::string type = chunk.value("type", "");
  const std::string item_id = chunk.value("item_id", "");

  if (type == "response.output_text.delta") {
    const std::string delta = chunk.value("delta", "");
    if (!delta.empty()) {
      result_.text += delta;
      StreamEvent out;
      out.kind = StreamEvent::Kind::TextDelta;
      out.text = delta;
      emit(out);
    }
    return;
  }
  if (type == "response.reasoning_summary_text.delta" || type == "response.reasoning_text.delta") {
    const std::string delta = chunk.value("delta", "");
    if (!delta.empty()) {
      result_.thinking += delta;
      StreamEvent out;
      out.kind = StreamEvent::Kind::ThinkingDelta;
      out.text = delta;
      emit(out);
    }
    return;
  }
  if (type == "response.refusal.delta") {
    const std::string delta = chunk.value("delta", "");
    if (!delta.empty()) {
      result_.text += delta;
      StreamEvent out;
      out.kind = StreamEvent::Kind::TextDelta;
      out.text = delta;
      emit(out);
    }
    return;
  }
  if (type == "response.output_item.added" || type == "response.output_item.done") {
    const auto item = chunk.find("item");
    if (item == chunk.end() || !item->is_object() || item->value("type", "") != "function_call") {
      return;
    }
    const std::string id = item->value("id", item_id);
    ToolCall& call = tool_for_item(id);
    if (call.id.empty()) {
      call.id = item->value("call_id", item->value("id", "call_responses"));
    }
    if (call.name.empty()) {
      call.name = item->value("name", "");
    }
    if (const auto arguments = item->find("arguments"); arguments != item->end() &&
                                                        arguments->is_string() &&
                                                        !arguments->get<std::string>().empty()) {
      call.arguments = arguments->get<std::string>();
    }
    if (type == "response.output_item.added") {
      StreamEvent out;
      out.kind = StreamEvent::Kind::ToolCallDelta;
      out.tool_index = call.index;
      out.tool_id = call.id;
      out.tool_name = call.name;
      emit(out);
    }
    return;
  }
  if (type == "response.function_call_arguments.delta") {
    const std::string delta = chunk.value("delta", "");
    if (delta.empty()) {
      return;
    }
    ToolCall& call = tool_for_item(item_id);
    call.arguments += delta;
    StreamEvent out;
    out.kind = StreamEvent::Kind::ToolCallDelta;
    out.tool_index = call.index;
    out.tool_id = call.id;
    out.tool_name = call.name;
    out.arguments_delta = delta;
    emit(out);
    return;
  }
  if (type == "response.function_call_arguments.done") {
    const std::string arguments = chunk.value("arguments", "");
    if (!arguments.empty()) {
      tool_for_item(item_id).arguments = arguments;
    }
    return;
  }
  if (type == "response.completed" || type == "response.incomplete") {
    finished_ = true;
    const auto response = chunk.find("response");
    if (response != chunk.end() && response->is_object()) {
      apply_usage(*response);
      result_.response_id = response->value("id", "");
      if (result_.text.empty()) {
        if (const auto output = response->find("output");
            output != response->end() && output->is_array()) {
          for (const auto& item : *output) {
            if (!item.is_object() || item.value("type", "") != "message") {
              continue;
            }
            const auto content = item.find("content");
            if (content == item.end() || !content->is_array()) {
              continue;
            }
            for (const auto& block : *content) {
              if (block.is_object() &&
                  (block.value("type", "") == "output_text" || block.value("type", "") == "text")) {
                result_.text += block.value("text", "");
              }
            }
          }
        }
      }
      if (const auto output = response->find("output");
          output != response->end() && output->is_array()) {
        for (const auto& item : *output) {
          if (!item.is_object() || item.value("type", "") != "function_call") {
            continue;
          }
          ToolCall& call = tool_for_item(item.value("id", ""));
          if (call.id.empty()) {
            call.id = item.value("call_id", item.value("id", "call_responses"));
          }
          if (call.name.empty()) {
            call.name = item.value("name", "");
          }
          if (const auto arguments = item.find("arguments");
              arguments != item.end() && arguments->is_string() &&
              !arguments->get<std::string>().empty()) {
            call.arguments = arguments->get<std::string>();
          }
        }
      }
      if (type == "response.incomplete") {
        const auto details = response->find("incomplete_details");
        const std::string reason = details != response->end() && details->is_object()
                                       ? details->value("reason", "")
                                       : std::string{};
        result_.stop_reason = reason == "max_output_tokens" ? "length" : "error";
      } else {
        result_.stop_reason = result_.has_tool_calls() ? "toolUse" : "stop";
      }
    }
    return;
  }
  if (type == "response.failed" || type == "error") {
    const auto response = chunk.find("response");
    if (response != chunk.end() && response->is_object()) {
      const auto error = response->find("error");
      error_ = error != response->end() && error->is_object()
                   ? error->value("message", "OpenAI Responses 请求失败")
                   : "OpenAI Responses 请求失败";
    } else {
      error_ = chunk.value("message", "OpenAI Responses 请求失败");
    }
    result_.stop_reason = "error";
    // 终态错误事件之后不可能再收到 response.completed；标记结束，避免
    // finish() 用“流中断”覆盖掉真正的错误信息并被上层当成可重试。
    finished_ = true;
  }
}

void ResponsesStreamParser::feed(std::string_view bytes) {
  sse_.feed(bytes, [this](pi::sse::Event&& event) { handle_sse(std::move(event)); });
}

void ResponsesStreamParser::finish() {
  if (!finished_) {
    throw ProviderError{ErrorKind::Network,
                        "Responses 流在 response.completed 之前中断，响应可能不完整", 0, std::nullopt, false};
  }
  if (result_.stop_reason.empty()) {
    result_.stop_reason = result_.has_tool_calls() ? "toolUse" : "stop";
  }
  StreamEvent event;
  event.kind = StreamEvent::Kind::Stop;
  event.stop_reason = result_.stop_reason;
  event.usage = result_.usage;
  emit(event);
}

namespace {

class ResponsesProvider final : public Provider {
public:
  explicit ResponsesProvider(Config config) : config_(std::move(config)) {}

  [[nodiscard]] Api api() const noexcept override { return Api::OpenAiResponses; }

  ChatResult chat(const ChatRequest& request, const EventCallback& on_event,
                  const std::atomic_bool* cancel) override {
    if (config_.api_key.empty()) {
      throw std::runtime_error("OpenAI Responses provider: 缺少 api_key");
    }

    std::string base = trim_trailing_slash(config_.base_url);
    if (base.empty()) {
      base = "https://api.openai.com/v1";
    }
    const std::string url = base.ends_with("/v1") ? base + "/responses" : base + "/v1/responses";
    const Json body = build_responses_body(config_, request);

    std::vector<std::string> headers{
        "Authorization: Bearer " + config_.api_key,
        "Content-Type: application/json",
        "Accept: text/event-stream",
    };
    append_session_affinity_headers(headers, config_.session_id,
                                    config_.send_session_affinity_headers,
                                    config_.session_affinity_format,
                                    SessionAffinityStyle::OpenAiResponses);
    headers.insert(headers.end(), config_.headers.begin(), config_.headers.end());
    headers.insert(headers.end(), request.extra_headers.begin(), request.extra_headers.end());

    for (int attempt = 0;; ++attempt) {
      ResponsesStreamParser parser(on_event);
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
        result.api = "openai-responses";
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

std::unique_ptr<Provider> make_responses_provider(Config config) {
  return std::make_unique<ResponsesProvider>(std::move(config));
}

} // namespace pi::provider
