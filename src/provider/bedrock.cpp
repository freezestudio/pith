#include "provider/bedrock.hpp"
#include "base/fs.hpp"
#include "base/json.hpp"

#include "provider/retry.hpp"
#include "base/aws_sign.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::provider {

namespace {

using Json = provider::Json;

std::string content_text(const Json& content) {
  if (content.is_string()) {
    return content.get<std::string>();
  }
  std::string out;
  if (content.is_array()) {
    for (const auto& block : content) {
      if (block.is_object() && block.value("type", "") == "text") {
        out += block.value("text", "");
      }
    }
  }
  return out;
}

Json bedrock_content(const Json& content, bool assistant) {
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
        parts.push_back(Json{{"text", text}});
      }
    } else if (type == "image" && !assistant) {
      std::string format = block.value("mimeType", "image/png");
      const std::size_t slash = format.find('/');
      if (slash != std::string::npos) {
        format = format.substr(slash + 1);
      }
      parts.push_back(Json{{"image", Json{{"format", format},
                                          {"source", Json{{"bytes", block.value("data", "")}}}}}});
    } else if (type == "toolCall" && assistant) {
      Json input = block.value("arguments", Json::object());
      if (!input.is_object()) {
        input = Json::object();
      }
      parts.push_back(Json{{"toolUse", Json{{"toolUseId", block.value("id", "")},
                                            {"name", block.value("name", "")},
                                            {"input", std::move(input)}}}});
    }
  }
  return parts;
}

std::string percent_encode(std::string_view text) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : text) {
    if (std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

struct AwsConfig {
  pi::aws::Credentials credentials;
  std::string region;
};

std::string aws_env(const char* name) {
  const char* value = std::getenv(name);
  return value == nullptr ? std::string{} : std::string{value};
}

std::map<std::string, std::string> read_ini_section(const std::filesystem::path& path,
                                                    const std::string& section) {
  std::map<std::string, std::string> values;
  std::ifstream in(path);
  if (!in) {
    return values;
  }
  std::string current;
  std::string line;
  while (std::getline(in, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
      line.pop_back();
    }
    if (line.empty() || line[0] == '#' || line[0] == ';') {
      continue;
    }
    if (line.front() == '[' && line.back() == ']') {
      current = line.substr(1, line.size() - 2);
      continue;
    }
    if (current != section) {
      continue;
    }
    const std::size_t equals = line.find('=');
    if (equals == std::string::npos) {
      continue;
    }
    std::string key = line.substr(0, equals);
    std::string value = line.substr(equals + 1);
    while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) {
      key.pop_back();
    }
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
      value.erase(value.begin());
    }
    values[key] = value;
  }
  return values;
}

AwsConfig load_aws_config(const Config& config) {
  AwsConfig out;
  out.credentials.access_key =
      config.aws_access_key.empty() ? aws_env("AWS_ACCESS_KEY_ID") : config.aws_access_key;
  out.credentials.secret_key =
      config.aws_secret_key.empty() ? aws_env("AWS_SECRET_ACCESS_KEY") : config.aws_secret_key;
  out.credentials.session_token =
      config.aws_session_token.empty() ? aws_env("AWS_SESSION_TOKEN") : config.aws_session_token;
  out.region = config.region.empty() ? aws_env("AWS_REGION") : config.region;
  if (out.region.empty()) {
    out.region = aws_env("AWS_DEFAULT_REGION");
  }

  const std::string profile = aws_env("AWS_PROFILE").empty() ? "default" : aws_env("AWS_PROFILE");
  const char* home = std::getenv("HOME");
  if (home != nullptr && *home != '\0') {
    const std::filesystem::path root = pi::fs::from_utf8(home) / ".aws";
    if (out.credentials.access_key.empty()) {
      const auto values = read_ini_section(root / "credentials", profile);
      const auto access = values.find("aws_access_key_id");
      const auto secret = values.find("aws_secret_access_key");
      if (access != values.end()) {
        out.credentials.access_key = access->second;
      }
      if (secret != values.end()) {
        out.credentials.secret_key = secret->second;
      }
      if (const auto token = values.find("aws_session_token"); token != values.end()) {
        out.credentials.session_token = token->second;
      }
    }
    if (out.region.empty()) {
      const std::string section = profile == "default" ? "default" : "profile " + profile;
      const auto values = read_ini_section(root / "config", section);
      if (const auto region = values.find("region"); region != values.end()) {
        out.region = region->second;
      }
    }
  }

  if (out.credentials.access_key.empty() || out.credentials.secret_key.empty()) {
    throw std::runtime_error(
        "Bedrock: 缺少 AWS 凭证（AWS_ACCESS_KEY_ID/AWS_SECRET_ACCESS_KEY 或 ~/.aws/credentials）");
  }
  if (out.region.empty()) {
    throw std::runtime_error("Bedrock: 缺少 region（AWS_REGION 或 AWS_DEFAULT_REGION）");
  }
  return out;
}

std::uint32_t read_u32(std::string_view bytes, std::size_t offset) {
  return (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset])) << 24) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1])) << 16) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2])) << 8) |
         static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3]));
}

std::string bedrock_stop_reason(const std::string& reason) {
  if (reason == "end_turn" || reason == "stop_sequence") {
    return "stop";
  }
  if (reason == "tool_use") {
    return "toolUse";
  }
  if (reason == "max_tokens") {
    return "length";
  }
  if (reason == "guardrail_intervened" || reason == "content_filtered") {
    return "error";
  }
  return reason.empty() ? "stop" : reason;
}

} // namespace

Json build_bedrock_body(const Config& config, const ChatRequest& request) {
  Json body = Json::object();
  if (!request.system.empty()) {
    body["system"] = Json::array({Json{{"text", request.system}}});
  }

  Json messages = Json::array();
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
      Json result = Json::object();
      result["toolUseId"] = message.value("toolCallId", "");
      Json result_content = Json::array();
      const Json blocks = message.value("content", Json::array());
      if (blocks.is_array()) {
        for (const auto& block : blocks) {
          const std::string type = block.value("type", "");
          if (type == "text") {
            result_content.push_back(Json{{"text", block.value("text", "")}});
          } else if (type == "image") {
            std::string format = block.value("mimeType", "image/png");
            const std::size_t slash = format.find('/');
            if (slash != std::string::npos) {
              format = format.substr(slash + 1);
            }
            result_content.push_back(
                Json{{"image", Json{{"format", format},
                                    {"source", Json{{"bytes", block.value("data", "")}}}}}});
          }
        }
      }
      if (result_content.empty()) {
        result_content.push_back(Json{{"text", content_text(*content)}});
      }
      result["content"] = std::move(result_content);
      result["status"] = message.value("isError", false) ? "error" : "success";
      Json part = Json{{"toolResult", std::move(result)}};
      if (!messages.empty() && messages.back().value("role", "") == "user" &&
          messages.back()["content"].is_array() && !messages.back()["content"].empty() &&
          messages.back()["content"][0].contains("toolResult")) {
        messages.back()["content"].push_back(std::move(part));
      } else {
        messages.push_back(Json{{"role", "user"}, {"content", Json::array({std::move(part)})}});
      }
      continue;
    }
    if (role != "user" && role != "assistant") {
      continue;
    }
    Json parts = bedrock_content(*content, role == "assistant");
    if (parts.empty()) {
      continue;
    }
    messages.push_back(Json{{"role", role}, {"content", std::move(parts)}});
  }
  body["messages"] = std::move(messages);

  if (!request.tools.empty()) {
    Json tools = Json::array();
    for (const auto& tool : request.tools) {
      tools.push_back(Json{{"toolSpec", Json{{"name", tool.name},
                                             {"description", tool.description},
                                             {"inputSchema", Json{{"json", tool.parameters}}}}}});
    }
    body["toolConfig"] = Json{{"tools", std::move(tools)}};
  }

  Json inference = Json::object();
  if (request.max_tokens > 0) {
    inference["maxTokens"] = request.max_tokens;
  }
  if (request.temperature) {
    inference["temperature"] = *request.temperature;
  }
  if (!inference.empty()) {
    body["inferenceConfig"] = std::move(inference);
  }
  if (config.bedrock_reasoning_effort) {
    // Kimi K3/GLM 5.3：off 发送 none，其余发送 resolution 后的 effort。
    std::string effort = "none";
    if (request.thinking) {
      effort = request.effort.empty() ? request.thinking_level : request.effort;
      if (effort == "minimal") {
        effort = "low";
      }
    }
    body["additionalModelRequestFields"] = Json{{"reasoning_effort", std::move(effort)}};
  }
  return body;
}

BedrockEventStreamParser::BedrockEventStreamParser(EventCallback on_event)
    : on_event_(std::move(on_event)) {
  result_.api = "bedrock-converse-stream";
}

void BedrockEventStreamParser::emit(const StreamEvent& event) {
  if (on_event_) {
    on_event_(event);
  }
}

void BedrockEventStreamParser::handle_event(
    const std::unordered_map<std::string, std::string>& headers, const Json& payload) {
  const auto event_type = headers.find(":event-type");
  if (event_type == headers.end()) {
    return;
  }
  const std::string& type = event_type->second;

  if (type == "contentBlockStart") {
    const auto start = payload.find("start");
    if (start != payload.end() && start->is_object()) {
      const auto tool = start->find("toolUse");
      if (tool != start->end() && tool->is_object()) {
        const int block = payload.value("contentBlockIndex", 0);
        ToolCall call;
        call.index = next_tool_index_++;
        call.id = tool->value("toolUseId", "call_bedrock_" + std::to_string(call.index));
        call.name = tool->value("name", "");
        block_tool_index_[block] = result_.tool_calls.size();
        result_.tool_calls.push_back(call);
        StreamEvent delta;
        delta.kind = StreamEvent::Kind::ToolCallDelta;
        delta.tool_index = call.index;
        delta.tool_id = call.id;
        delta.tool_name = call.name;
        emit(delta);
      }
    }
    return;
  }

  if (type == "contentBlockDelta") {
    const auto delta = payload.find("delta");
    if (delta == payload.end() || !delta->is_object()) {
      return;
    }
    if (const auto text = delta->find("text"); text != delta->end() && text->is_string()) {
      const std::string value = text->get<std::string>();
      result_.text += value;
      StreamEvent delta_event;
      delta_event.kind = StreamEvent::Kind::TextDelta;
      delta_event.text = value;
      emit(delta_event);
    } else if (const auto tool = delta->find("toolUse");
               tool != delta->end() && tool->is_object()) {
      const int block = payload.value("contentBlockIndex", 0);
      const auto it = block_tool_index_.find(block);
      if (it == block_tool_index_.end()) {
        return;
      }
      ToolCall& call = result_.tool_calls[it->second];
      const std::string input = tool->value("input", "");
      call.arguments += input;
      StreamEvent delta_event;
      delta_event.kind = StreamEvent::Kind::ToolCallDelta;
      delta_event.tool_index = call.index;
      delta_event.tool_id = call.id;
      delta_event.tool_name = call.name;
      delta_event.arguments_delta = input;
      emit(delta_event);
    }
    return;
  }

  if (type == "messageStop") {
    finished_ = true;
    result_.stop_reason = bedrock_stop_reason(payload.value("stopReason", ""));
    return;
  }

  if (type == "metadata") {
    const auto usage = payload.find("usage");
    if (usage != payload.end() && usage->is_object()) {
      result_.usage.input_tokens = usage->value("inputTokens", 0);
      result_.usage.output_tokens = usage->value("outputTokens", 0);
      result_.usage.total_tokens = usage->value("totalTokens", 0);
      result_.usage.cache_read_tokens = usage->value("cacheReadInputTokens", 0);
      result_.usage.cache_write_tokens = usage->value("cacheWriteInputTokens", 0);
    }
    return;
  }

  if (type == "internalServerException" || type == "modelStreamErrorException" ||
      type == "validationException" || type == "throttlingException" ||
      type == "serviceUnavailableException") {
    error_ = payload.value("message", "Bedrock 流错误: " + type);
    result_.stop_reason = "error";
  }
}

void BedrockEventStreamParser::parse_frame(std::string_view frame) {
  if (frame.size() < 16) {
    return;
  }
  const std::uint32_t header_length = read_u32(frame, 4);
  if (12 + header_length + 4 > frame.size()) {
    error_ = "Bedrock eventstream header 越界";
    return;
  }

  std::unordered_map<std::string, std::string> headers;
  std::size_t offset = 12;
  const std::size_t headers_end = 12 + header_length;
  while (offset < headers_end) {
    const std::uint8_t name_length = static_cast<std::uint8_t>(frame[offset++]);
    if (offset + name_length > headers_end) {
      return;
    }
    const std::string name{frame.substr(offset, name_length)};
    offset += name_length;
    if (offset >= headers_end) {
      return;
    }
    const std::uint8_t type = static_cast<std::uint8_t>(frame[offset++]);
    if (type == 7) {
      if (offset + 2 > headers_end) {
        return;
      }
      const std::uint16_t length =
          static_cast<std::uint16_t>((static_cast<unsigned char>(frame[offset]) << 8) |
                                     static_cast<unsigned char>(frame[offset + 1]));
      offset += 2;
      if (offset + length > headers_end) {
        return;
      }
      headers.emplace(name, std::string{frame.substr(offset, length)});
      offset += length;
    } else if (type == 6) {
      if (offset + 2 > headers_end) {
        return;
      }
      const std::uint16_t length =
          static_cast<std::uint16_t>((static_cast<unsigned char>(frame[offset]) << 8) |
                                     static_cast<unsigned char>(frame[offset + 1]));
      offset += 2 + length;
    } else if (type == 0 || type == 1) {
      // bool
    } else if (type == 2) {
      offset += 1;
    } else if (type == 3) {
      offset += 2;
    } else if (type == 4) {
      offset += 4;
    } else if (type == 5 || type == 8) {
      offset += 8;
    } else if (type == 9) {
      offset += 16;
    } else {
      return;
    }
  }

  const std::size_t payload_start = headers_end;
  const std::size_t payload_length = frame.size() - payload_start - 4;
  if (payload_length == 0) {
    return;
  }
  Json payload;
  try {
    payload = Json::parse(frame.substr(payload_start, payload_length));
  } catch (const std::exception&) {
    return;
  }
  handle_event(headers, payload);
}

void BedrockEventStreamParser::feed(std::string_view bytes) {
  buffer_.append(bytes);
  while (buffer_.size() >= 12) {
    const std::uint32_t total = read_u32(buffer_, 0);
    if (total < 16 || total > 64 * 1024 * 1024) {
      error_ = "Bedrock eventstream 帧长度非法";
      buffer_.clear();
      return;
    }
    if (buffer_.size() < total) {
      break;
    }
    parse_frame(std::string_view{buffer_}.substr(0, total));
    buffer_.erase(0, total);
  }
}

void BedrockEventStreamParser::finish() {
  if (!finished_) {
    throw ProviderError{ErrorKind::Network,
                        "Bedrock 流在 messageStop 之前中断，响应可能不完整", 0, std::nullopt, false};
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

class BedrockProvider final : public Provider {
public:
  explicit BedrockProvider(Config config) : config_(std::move(config)) {}

  [[nodiscard]] Api api() const noexcept override { return Api::AwsBedrock; }

  ChatResult chat(const ChatRequest& request, const EventCallback& on_event,
                  const std::atomic_bool* cancel) override {
    const AwsConfig aws = load_aws_config(config_);
    std::string base = config_.base_url;
    if (base.empty()) {
      base = "https://bedrock-runtime." + aws.region + ".amazonaws.com";
    }
    while (!base.empty() && base.back() == '/') {
      base.pop_back();
    }
    const std::string url = base + "/model/" + percent_encode(config_.model) + "/converse-stream";
    const Json body = build_bedrock_body(config_, request);
    const std::string payload = dump_json(body);

    for (int attempt = 0;; ++attempt) {
      std::vector<std::string> headers = pi::aws::sign_v4(
          "POST", url, payload, aws.region, "bedrock", aws.credentials,
          {"Content-Type: application/json", "Accept: application/vnd.amazon.eventstream"});
      headers.insert(headers.end(), request.extra_headers.begin(), request.extra_headers.end());
      std::string response_body;
      bool too_large = false;
      const HttpResponse response = post_json_stream(
          url, headers, payload,
          [&response_body, &too_large](std::string_view bytes) {
            if (response_body.size() + bytes.size() > 64 * 1024 * 1024) {
              too_large = true;
              return;
            }
            response_body.append(bytes);
          },
          config_.timeout_ms, cancel, config_.on_response);

      if (response.ok()) {
        if (too_large) {
          throw std::runtime_error("Bedrock 响应过大");
        }
        BedrockEventStreamParser parser(on_event);
        parser.feed(response_body);
        parser.finish();
        if (!parser.error().empty()) {
          throw std::runtime_error(parser.error());
        }
        ChatResult result = parser.result();
        result.provider = config_.provider;
        result.api = "bedrock-converse-stream";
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

std::unique_ptr<Provider> make_bedrock_provider(Config config) {
  return std::make_unique<BedrockProvider>(std::move(config));
}

} // namespace pi::provider
