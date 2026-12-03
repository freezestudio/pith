#include "provider/anthropic.hpp"
#include "provider/azure.hpp"
#include "provider/bedrock.hpp"
#include "provider/google.hpp"
#include "provider/openai.hpp"
#include "provider/relay.hpp"
#include "provider/request_json.hpp"
#include "provider/stream_event_batcher.hpp"
#include "provider/stream_event_json.hpp"
#include "provider/responses.hpp"
#include "provider/types.hpp"

#include "provider/http.hpp"
#include "provider/retry.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

using pi::provider::AnthropicStreamParser;
using pi::provider::ChatRequest;
using pi::provider::Config;
using pi::provider::Json;
using pi::provider::OpenAiStreamParser;
using pi::provider::StreamEvent;
using pi::provider::ToolSpec;

std::size_t count_kind(const std::vector<StreamEvent>& events, StreamEvent::Kind kind) {
  std::size_t n = 0;
  for (const auto& event : events) {
    if (event.kind == kind) {
      ++n;
    }
  }
  return n;
}

Json user_text(const std::string& text) {
  Json block = Json::object();
  block["type"] = "text";
  block["text"] = text;
  Json message = Json::object();
  message["role"] = "user";
  message["content"] = Json::array({std::move(block)});
  message["timestamp"] = 0;
  return message;
}

// 与 DeepSeek 实测输出同构的流片段。
constexpr const char* kOpenAiStream =
    R"(data: {"id":"chatcmpl-1","object":"chat.completion.chunk","model":"deepseek-flash","choices":[{"index":0,"delta":{"role":"assistant","content":""},"finish_reason":null}]})"
    "\n\n"
    R"(data: {"choices":[{"index":0,"delta":{"content":"你好"},"finish_reason":null}]})"
    "\n\n"
    R"(data: {"choices":[{"index":0,"delta":{"reasoning_content":"先想一想"},"finish_reason":null}]})"
    "\n\n"
    R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_1","type":"function","function":{"name":"get_weather","arguments":""}}]},"finish_reason":null}]})"
    "\n\n"
    R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"arguments":"{\"city\""}}]},"finish_reason":null}]})"
    "\n\n"
    R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"arguments":":\"北京\"}"}}]},"finish_reason":null}]})"
    "\n\n"
    R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":1,"id":"call_2","type":"function","function":{"name":"get_time","arguments":"{}"}}]},"finish_reason":null}]})"
    "\n\n"
    R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}],"usage":{"prompt_tokens":10,"completion_tokens":5,"total_tokens":15,"prompt_cache_hit_tokens":4,"completion_tokens_details":{"reasoning_tokens":2}}})"
    "\n\n"
    "data: [DONE]\n\n";

constexpr const char* kAnthropicStream =
    "event: message_start\n"
    R"(data: {"type":"message_start","message":{"id":"msg_1","type":"message","role":"assistant","model":"deepseek-flash","content":[],"stop_reason":null,"usage":{"input_tokens":20,"cache_creation_input_tokens":0,"cache_read_input_tokens":5,"output_tokens":0}}})"
    "\n\n"
    "event: content_block_start\n"
    R"(data: {"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":"","signature":""}})"
    "\n\n"
    "event: content_block_delta\n"
    R"(data: {"type":"content_block_delta","index":0,"delta":{"type":"thinking_delta","thinking":"想一想"}})"
    "\n\n"
    "event: content_block_delta\n"
    R"(data: {"type":"content_block_delta","index":0,"delta":{"type":"signature_delta","signature":"sig-1"}})"
    "\n\n"
    "event: content_block_stop\n"
    R"(data: {"type":"content_block_stop","index":0})"
    "\n\n"
    "event: content_block_start\n"
    R"(data: {"type":"content_block_start","index":1,"content_block":{"type":"text","text":""}})"
    "\n\n"
    "event: content_block_delta\n"
    R"(data: {"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"好的"}})"
    "\n\n"
    "event: content_block_start\n"
    R"(data: {"type":"content_block_start","index":2,"content_block":{"type":"tool_use","id":"toolu_1","name":"get_weather","input":{}}})"
    "\n\n"
    "event: content_block_delta\n"
    R"(data: {"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":"{\"city\":"}})"
    "\n\n"
    "event: content_block_delta\n"
    R"(data: {"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":"\"上海\"}"}})"
    "\n\n"
    "event: content_block_stop\n"
    R"(data: {"type":"content_block_stop","index":2})"
    "\n\n"
    "event: message_delta\n"
    R"(data: {"type":"message_delta","delta":{"stop_reason":"tool_use","stop_sequence":null},"usage":{"input_tokens":20,"cache_read_input_tokens":5,"output_tokens":42}})"
    "\n\n"
    "event: message_stop\n"
    R"(data: {"type":"message_stop"})"
    "\n\n";

struct HttpReply {
  int status = 200;
  std::string body;
  std::string headers;
};

std::string read_http_request(int client) {
  std::string data;
  char buffer[4096];
  while (data.find("\r\n\r\n") == std::string::npos) {
    const ssize_t n = ::read(client, buffer, sizeof(buffer));
    if (n <= 0) {
      return data;
    }
    data.append(buffer, static_cast<std::size_t>(n));
    if (data.size() > 4 * 1024 * 1024) {
      return data;
    }
  }
  const std::size_t header_end = data.find("\r\n\r\n") + 4;
  std::size_t content_length = 0;
  std::string lower = data.substr(0, header_end);
  for (char& c : lower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  const std::size_t key = lower.find("content-length:");
  if (key != std::string::npos) {
    content_length = static_cast<std::size_t>(std::strtoul(data.c_str() + key + 15, nullptr, 10));
  }
  while (data.size() < header_end + content_length) {
    const ssize_t n = ::read(client, buffer, sizeof(buffer));
    if (n <= 0) {
      break;
    }
    data.append(buffer, static_cast<std::size_t>(n));
  }
  return data;
}

class LocalHttpServer {
public:
  explicit LocalHttpServer(std::vector<HttpReply> replies) : replies_(std::move(replies)) {
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::listen(fd_, 8) != 0) {
      return;
    }
    socklen_t length = sizeof(address);
    ::getsockname(fd_, reinterpret_cast<sockaddr*>(&address), &length);
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { run(); });
  }

  ~LocalHttpServer() {
    if (fd_ >= 0) {
      ::shutdown(fd_, SHUT_RDWR);
      ::close(fd_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  [[nodiscard]] int port() const { return port_; }
  [[nodiscard]] std::size_t request_count() const { return request_count_; }
  [[nodiscard]] std::string last_request() const {
    std::lock_guard lock(mutex_);
    return last_request_;
  }

  [[nodiscard]] std::vector<std::string> requests() const {
    std::lock_guard lock(mutex_);
    return requests_;
  }

private:
  void run() {
    for (const auto& reply : replies_) {
      const int client = ::accept(fd_, nullptr, nullptr);
      if (client < 0) {
        return;
      }
      {
        std::lock_guard lock(mutex_);
        last_request_ = read_http_request(client);
        requests_.push_back(last_request_);
      }
      ++request_count_;
      std::string response = "HTTP/1.1 " + std::to_string(reply.status) + " X\r\n";
      response += "Content-Type: text/event-stream\r\n";
      response += "Content-Length: " + std::to_string(reply.body.size()) + "\r\n";
      response += "Connection: close\r\n";
      response += reply.headers;
      response += "\r\n";
      response += reply.body;
      std::size_t sent = 0;
      while (sent < response.size()) {
        const ssize_t n = ::write(client, response.data() + sent, response.size() - sent);
        if (n <= 0) {
          break;
        }
        sent += static_cast<std::size_t>(n);
      }
      ::close(client);
    }
  }

  int fd_ = -1;
  int port_ = 0;
  std::vector<HttpReply> replies_;
  std::thread thread_;
  std::atomic_size_t request_count_{0};
  mutable std::mutex mutex_;
  std::string last_request_;
  std::vector<std::string> requests_;
};

// 只发一轮 SSE 后挂起的 server，用于验证 idle 超时与 abort 部分结果。
class SlowStreamServer {
public:
  SlowStreamServer(std::string body, int delay_ms) : body_(std::move(body)), delay_ms_(delay_ms) {
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::listen(fd_, 4) != 0) {
      return;
    }
    socklen_t length = sizeof(address);
    ::getsockname(fd_, reinterpret_cast<sockaddr*>(&address), &length);
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { run(); });
  }

  ~SlowStreamServer() {
    if (fd_ >= 0) {
      ::shutdown(fd_, SHUT_RDWR);
      ::close(fd_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  [[nodiscard]] int port() const { return port_; }

private:
  void run() {
    const int client = ::accept(fd_, nullptr, nullptr);
    if (client < 0) {
      return;
    }
    char buffer[4096];
    const ssize_t ignored = ::read(client, buffer, sizeof(buffer));
    (void)ignored;
    std::string head = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
    head += body_;
    std::size_t sent = 0;
    while (sent < head.size()) {
      const ssize_t n = ::write(client, head.data() + sent, head.size() - sent);
      if (n <= 0) {
        break;
      }
      sent += static_cast<std::size_t>(n);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms_));
    ::close(client);
  }

  int fd_ = -1;
  int port_ = 0;
  std::string body_;
  int delay_ms_;
  std::thread thread_;
};

void test_stream_idle_timeout() {
  SlowStreamServer server(R"(data: {"choices":[{"index":0,"delta":{"content":"半"}}]})" "\n\n",
                          3000);
  std::string received;
  const auto started = std::chrono::steady_clock::now();
  const auto response = pi::provider::post_json_stream(
      "http://127.0.0.1:" + std::to_string(server.port()) + "/v1/chat/completions", {}, "{}",
      [&](std::string_view bytes) { received.append(bytes); }, 1200, nullptr, {});
  const auto elapsed = std::chrono::steady_clock::now() - started;
  check(!response.ok(), "timeout: 停滞的流被判失败");
  check(response.error == "timeout", "timeout: 错误标记为 idle timeout");
  check(elapsed < std::chrono::milliseconds(2800), "timeout: 按 idle 时间而不是总时长");
  check(!received.empty(), "timeout: 已收到部分数据");
}

void test_abort_keeps_partial() {
  SlowStreamServer server(R"(data: {"choices":[{"index":0,"delta":{"content":"半截"}}]})" "\n\n",
                          2000);
  pi::provider::Config config;
  config.base_url = "http://127.0.0.1:" + std::to_string(server.port());
  config.api_key = "test";
  config.model = "test-model";
  config.timeout_ms = 5000;
  auto provider = pi::provider::make_openai_provider(config);
  pi::provider::ChatRequest request;
  request.messages.push_back(pi::provider::Json{{"role", "user"}, {"content", "hi"}});
  std::atomic_bool cancel{false};
  bool aborted_with_partial = false;
  try {
    provider->chat(
        request,
        [&](const pi::provider::StreamEvent& event) {
          if (event.kind == pi::provider::StreamEvent::Kind::TextDelta) {
            cancel.store(true);
          }
        },
        &cancel);
  } catch (const pi::provider::ProviderError& error) {
    aborted_with_partial =
        error.kind == pi::provider::ErrorKind::Aborted && error.partial.has_value() &&
        error.partial->text == "半截";
  }
  check(aborted_with_partial, "abort: ProviderError 携带已输出的部分文本");
}

constexpr const char* kGoogleStream =
    R"(data: {"candidates":[{"content":{"parts":[{"text":"你好","thoughtSignature":"sig-text"},{"text":"想","thought":true,"thoughtSignature":"sig-th"}]},"index":0}]})"
    "\n\n"
    R"(data: {"candidates":[{"content":{"parts":[{"functionCall":{"name":"get_weather","args":{"city":"北京"}},"thoughtSignature":"sig-tool"}]},"finishReason":"STOP"}],"usageMetadata":{"promptTokenCount":10,"candidatesTokenCount":5,"totalTokenCount":15,"cachedContentTokenCount":2,"thoughtsTokenCount":1}})"
    "\n\n";

constexpr const char* kResponsesStream =
    R"(data: {"type":"response.output_text.delta","delta":"你好"})"
    "\n\n"
    R"(data: {"type":"response.output_item.added","item":{"id":"item_1","type":"function_call","call_id":"call_1","name":"get_weather","arguments":""}})"
    "\n\n"
    R"(data: {"type":"response.function_call_arguments.delta","item_id":"item_1","delta":"{\"city\":"})"
    "\n\n"
    R"(data: {"type":"response.function_call_arguments.delta","item_id":"item_1","delta":"\"北京\"}"})"
    "\n\n"
    R"(data: {"type":"response.completed","response":{"id":"resp_1","usage":{"input_tokens":20,"output_tokens":5,"total_tokens":25,"input_tokens_details":{"cached_tokens":3}}}})"
    "\n\n";

void test_google_parser() {
  std::vector<StreamEvent> events;
  pi::provider::GoogleStreamParser parser(
      [&](const StreamEvent& event) { events.push_back(event); });
  parser.feed(kGoogleStream);
  parser.finish();

  const auto& result = parser.result();
  check(result.text == "你好", "google: 文本");
  check(result.thinking == "想", "google: thinking");
  check(result.tool_calls.size() == 1, "google: tool call");
  if (!result.tool_calls.empty()) {
    check(result.tool_calls[0].name == "get_weather", "google: tool name");
    check(result.tool_calls[0].arguments.find("北京") != std::string::npos, "google: tool args");
  }
  check(result.stop_reason == "toolUse", "google: stop reason");
  check(result.usage.total_tokens == 15 && result.usage.cache_read_tokens == 2, "google: usage");
  check(result.usage.input_tokens == 8, "google: input 不含缓存命中");
  check(result.usage.output_tokens == 6 && result.usage.reasoning_tokens == 1,
        "google: thoughts 计入 output");
  check(result.thinking_signature == "sig-th", "google: thinking signature");
  check(result.text_signature == "sig-text", "google: text signature");
  check(result.tool_calls.size() == 1 &&
            result.tool_calls[0].thought_signature == "sig-tool",
        "google: tool thought signature");
  check(count_kind(events, StreamEvent::Kind::TextDelta) == 1, "google: text delta");
  check(count_kind(events, StreamEvent::Kind::ThinkingDelta) == 1, "google: thinking delta");
  check(count_kind(events, StreamEvent::Kind::ToolCallDelta) == 1, "google: tool delta");
}

void test_responses_parser() {
  std::vector<StreamEvent> events;
  pi::provider::ResponsesStreamParser parser(
      [&](const StreamEvent& event) { events.push_back(event); });
  parser.feed(kResponsesStream);
  parser.finish();

  const auto& result = parser.result();
  check(result.text == "你好", "responses: 文本");
  check(result.tool_calls.size() == 1, "responses: tool call");
  if (!result.tool_calls.empty()) {
    check(result.tool_calls[0].id == "call_1", "responses: call id");
    check(result.tool_calls[0].name == "get_weather", "responses: tool name");
    check(result.tool_calls[0].arguments.find("北京") != std::string::npos, "responses: tool args");
  }
  check(result.stop_reason == "toolUse", "responses: stop reason");
  check(result.usage.total_tokens == 25 && result.usage.cache_read_tokens == 3, "responses: usage");
  check(result.usage.input_tokens == 17, "responses: input 不含缓存命中");
  check(result.response_id == "resp_1", "responses: response id");
  check(count_kind(events, StreamEvent::Kind::TextDelta) == 1, "responses: text delta");
  check(count_kind(events, StreamEvent::Kind::ToolCallDelta) >= 1, "responses: tool delta");
}

bool near(double a, double b) {
  return std::abs(a - b) < 1e-9;
}

void test_cost_helpers() {
  using pi::provider::CostRates;
  using pi::provider::Usage;

  Usage usage;
  usage.input_tokens = 1'000'000;
  usage.output_tokens = 500'000;
  usage.cache_read_tokens = 250'000;
  usage.cache_write_tokens = 10'000;

  const CostRates rates{1.5, 2.5, 0.1, 0.2};
  check(rates.any(), "cost: 单价非空");
  pi::provider::apply_cost(usage, rates);
  check(near(usage.cost_input, 1.5), "cost: input 单价");
  check(near(usage.cost_output, 1.25), "cost: output 单价");
  check(near(usage.cost_cache_read, 0.025), "cost: cacheRead 单价");
  check(near(usage.cost_cache_write, 0.002), "cost: cacheWrite 单价");
  check(near(usage.cost, 2.777), "cost: total 为四项之和");

  const Json json = pi::provider::usage_to_json(usage);
  check(json["input"] == 1'000'000 && json["cacheRead"] == 250'000, "cost: token 透传");
  check(json["cost"].is_object(), "cost: json 对象");
  check(near(json["cost"].value("input", 0.0), 1.5), "cost: json input");
  check(near(json["cost"].value("output", 0.0), 1.25), "cost: json output");
  check(near(json["cost"].value("cacheRead", 0.0), 0.025), "cost: json cacheRead");
  check(near(json["cost"].value("cacheWrite", 0.0), 0.002), "cost: json cacheWrite");
  check(near(json["cost"].value("total", 0.0), 2.777), "cost: json total");

  Usage long_write;
  long_write.input_tokens = 1'000'000;
  long_write.cache_write_tokens = 10'000;
  long_write.cache_write_1h_tokens = 4'000;
  pi::provider::apply_cost(long_write, CostRates{1.5, 2.5, 0.1, 0.2});
  check(near(long_write.cost_cache_write, (6'000 * 0.2 + 4'000 * 1.5 * 2) / 1'000'000.0),
        "cost: 1h cache write 2× input");

  Usage free;
  free.input_tokens = 100;
  free.output_tokens = 100;
  pi::provider::apply_cost(free, CostRates{});
  check(free.cost == 0.0 && !CostRates{}.any(), "cost: 无单价时为 0");

  using pi::provider::CostTier;
  CostRates tiered{1.0, 2.0, 0.1, 0.2, {CostTier{1'000'000, 3.0, 4.0, 0.2, 0.4}}};
  Usage large;
  large.input_tokens = 2'000'000;
  large.output_tokens = 100'000;
  large.cache_read_tokens = 500'000;
  pi::provider::apply_cost(large, tiered);
  check(near(large.cost_input, 6.0), "cost tier: input 使用高档");
  check(near(large.cost_output, 0.4), "cost tier: output 使用高档");
  check(near(large.cost_cache_read, 0.1), "cost tier: cacheRead 使用高档");
  check(near(large.cost, 6.5), "cost tier: total");

  Usage small;
  small.input_tokens = 500'000;
  small.output_tokens = 100'000;
  pi::provider::apply_cost(small, tiered);
  check(near(small.cost_input, 0.5), "cost tier: 未达阈值用基础价");
}

void test_google_body() {
  Config config;
  config.model = "gemini-2.5-pro";
  ChatRequest request;
  request.system = "SYS";
  request.messages.push_back(user_text("hi"));
  Json assistant = Json::object();
  assistant["role"] = "assistant";
  assistant["content"] = Json::array(
      {Json{{"type", "text"}, {"text", "ok"}, {"textSignature", "text-sig"}},
       Json{{"type", "toolCall"},
            {"id", "call_1"},
            {"name", "get_weather"},
            {"arguments", Json{{"city", "北京"}}},
            {"thoughtSignature", "tool-sig"}}});
  request.messages.push_back(assistant);
  Json tool = Json::object();
  tool["role"] = "toolResult";
  tool["toolCallId"] = "call_1";
  tool["toolName"] = "get_weather";
  tool["content"] = Json::array({Json{{"type", "text"}, {"text", "晴"}}});
  request.messages.push_back(tool);
  ToolSpec spec;
  spec.name = "get_weather";
  spec.description = "weather";
  spec.parameters = Json::parse(
      R"({"type":"object","properties":{"city":{"type":"string"}},"required":["city"]})");
  request.tools.push_back(spec);
  request.reasoning_model = true;
  request.thinking = true;
  request.thinking_level = "medium";

  const Json body = pi::provider::build_google_body(config, request);
  check(body["systemInstruction"]["parts"][0]["text"] == "SYS", "google body: system");
  check(body["contents"].size() == 3, "google body: contents");
  check(body["contents"][1]["role"] == "model", "google body: assistant role");
  check(body["contents"][1]["parts"][1].contains("functionCall"), "google body: functionCall");
  check(body["contents"][2]["parts"][0]["functionResponse"]["name"] == "get_weather",
        "google body: functionResponse");
  check(body["tools"][0]["functionDeclarations"][0]["name"] == "get_weather", "google body: tools");
  check(body["generationConfig"]["thinkingConfig"]["includeThoughts"] == true,
        "google body: includeThoughts");
  check(body["generationConfig"]["thinkingConfig"]["thinkingLevel"] == "MEDIUM",
        "google body: thinkingLevel");
  check(body["contents"][1]["parts"][0]["thoughtSignature"] == "text-sig",
        "google body: 回放 text signature");
  check(body["contents"][1]["parts"][1]["thoughtSignature"] == "tool-sig",
        "google body: 回放 tool signature");

  ChatRequest off = request;
  off.thinking = false;
  const Json off_body = pi::provider::build_google_body(config, off);
  check(off_body["generationConfig"]["thinkingConfig"]["thinkingBudget"] == 0,
        "google body: 关闭 thinking");
}

void test_responses_body() {
  Config config;
  config.model = "gpt-test";
  ChatRequest request;
  request.system = "SYS";
  request.messages.push_back(user_text("hi"));
  Json assistant = Json::object();
  assistant["role"] = "assistant";
  assistant["content"] = Json::array(
      {Json{{"type", "text"}, {"text", "ok"}}, Json{{"type", "toolCall"},
                                                    {"id", "call_1"},
                                                    {"name", "get_weather"},
                                                    {"arguments", Json{{"city", "北京"}}}}});
  request.messages.push_back(assistant);
  Json tool = Json::object();
  tool["role"] = "toolResult";
  tool["toolCallId"] = "call_1";
  tool["toolName"] = "get_weather";
  tool["content"] = Json::array({Json{{"type", "text"}, {"text", "晴"}}});
  request.messages.push_back(tool);
  ToolSpec spec;
  spec.name = "get_weather";
  spec.description = "weather";
  spec.parameters = Json::parse(R"({"type":"object","properties":{}})");
  request.tools.push_back(spec);

  const Json body = pi::provider::build_responses_body(config, request);
  check(body["instructions"] == "SYS", "responses body: instructions");
  check(body["input"].size() == 4, "responses body: input items");
  check(body["input"][2].value("type", "") == "function_call", "responses body: function_call");
  check(body["input"][3].value("type", "") == "function_call_output",
        "responses body: function output");
  check(body["input"][3].value("call_id", "") == "call_1", "responses body: call id");
  check(body["tools"][0].value("type", "") == "function", "responses body: tools");
}

void test_openai_parser() {
  std::vector<StreamEvent> events;
  OpenAiStreamParser parser([&](const StreamEvent& event) { events.push_back(event); });
  parser.feed(kOpenAiStream);
  parser.finish();

  const auto& result = parser.result();
  check(result.text == "你好", "openai: 文本增量拼接");
  check(result.thinking == "先想一想", "openai: thinking 增量拼接");
  check(result.response_id == "chatcmpl-1", "openai: response id");
  check(result.tool_calls.size() == 2, "openai: 工具调用数量");
  if (result.tool_calls.size() == 2) {
    check(result.tool_calls[0].id == "call_1", "openai: 工具 id");
    check(result.tool_calls[0].name == "get_weather", "openai: 工具名");
    check(result.tool_calls[0].arguments == R"({"city":"北京"})", "openai: 参数增量拼接");
    check(result.tool_calls[0].parsed_arguments().value("city", "") == "北京",
          "openai: 参数可解析");

    check(result.tool_calls[1].name == "get_time", "openai: 第二个工具名");
    check(result.tool_calls[1].arguments == "{}", "openai: 第二个工具参数");
  }
  check(result.stop_reason == "toolUse", "openai: stopReason 映射");
  check(result.usage.input_tokens == 6, "openai: input = prompt - cached");
  check(result.usage.cache_read_tokens == 4, "openai: cacheRead");
  check(result.usage.output_tokens == 5, "openai: output");
  check(result.usage.reasoning_tokens == 2, "openai: reasoning");
  check(result.usage.total_tokens == 15, "openai: total");

  check(count_kind(events, StreamEvent::Kind::TextDelta) == 1, "openai: text 事件");
  check(count_kind(events, StreamEvent::Kind::ThinkingDelta) == 1, "openai: thinking 事件");
  check(count_kind(events, StreamEvent::Kind::ToolCallDelta) == 4, "openai: tool 增量事件");
  check(count_kind(events, StreamEvent::Kind::Stop) == 1, "openai: stop 事件");
}

void test_openai_reasoning_variants() {
  OpenAiStreamParser parser;
  parser.feed(
      R"(data: {"choices":[{"index":0,"delta":{"reasoning":"先想"}}]})" "\n\n");
  parser.feed(
      R"(data: {"choices":[{"index":0,"delta":{"reasoning":"一下","reasoning_content":"一下"}}]})"
      "\n\n");
  parser.feed(
      R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}],"usage":{"prompt_tokens":100,"completion_tokens":10,"total_tokens":110,"prompt_tokens_details":{"cached_tokens":20,"cache_write_tokens":5}}})"
      "\n\n");
  parser.feed("data: [DONE]\n\n");
  parser.finish();
  const auto& result = parser.result();
  check(result.thinking == "先想一下", "openai reasoning: reasoning 字段");
  check(result.usage.cache_write_tokens == 5, "openai usage: cache_write_tokens");
  check(result.usage.input_tokens == 75, "openai usage: input 扣除 read/write");
  check(result.usage.cache_read_tokens == 20, "openai usage: cache read");
}

void test_openai_parser_chunked() {
  std::vector<StreamEvent> events;
  OpenAiStreamParser parser([&](const StreamEvent& event) { events.push_back(event); });

  // 逐字节喂入，验证 SSE 分帧与 UTF-8 跨块。
  const std::string_view input{kOpenAiStream};
  for (char byte : input) {
    parser.feed(std::string_view{&byte, 1});
  }
  parser.finish();

  check(parser.result().text == "你好", "openai: 逐字节喂入");
  check(parser.result().tool_calls.size() == 2, "openai: 逐字节喂入工具调用");
}

void test_anthropic_parser() {
  std::vector<StreamEvent> events;
  AnthropicStreamParser parser([&](const StreamEvent& event) { events.push_back(event); });
  parser.feed(kAnthropicStream);
  parser.finish();

  const auto& result = parser.result();
  check(result.thinking == "想一想", "anthropic: thinking 拼接");
  check(result.thinking_signature == "sig-1", "anthropic: signature 拼接");
  check(result.text == "好的", "anthropic: 文本拼接");
  check(result.tool_calls.size() == 1, "anthropic: 工具数量");
  if (result.tool_calls.size() == 1) {
    check(result.tool_calls[0].id == "toolu_1", "anthropic: 工具 id");
    check(result.tool_calls[0].name == "get_weather", "anthropic: 工具名");
    check(result.tool_calls[0].parsed_arguments().value("city", "") == "上海",
          "anthropic: 参数解析");
  }
  check(result.stop_reason == "toolUse", "anthropic: stopReason");
  check(result.usage.input_tokens == 20, "anthropic: input");
  check(result.usage.cache_read_tokens == 5, "anthropic: cacheRead");
  check(result.usage.output_tokens == 42, "anthropic: output");
  check(result.usage.total_tokens == 67, "anthropic: total");
  check(count_kind(events, StreamEvent::Kind::ToolCallDelta) == 2, "anthropic: tool 增量事件");
  check(count_kind(events, StreamEvent::Kind::Stop) == 1, "anthropic: stop 事件");
}

void test_truncated_streams() {
  const auto throws = [](auto& parser) {
    try {
      parser.finish();
    } catch (const std::exception&) {
      return true;
    }
    return false;
  };

  {
    OpenAiStreamParser parser;
    parser.feed(R"(data: {"choices":[{"index":0,"delta":{"content":"半"}}]})" "\n\n");
    check(throws(parser), "truncated: OpenAI 无 finish_reason/[DONE] 报错");
  }
  {
    OpenAiStreamParser parser;
    parser.feed(R"(data: {"choices":[{"index":0,"delta":{"content":"半"},"finish_reason":"stop"}]})"
                "\n\n");
    check(!throws(parser), "truncated: OpenAI 有 finish_reason 可结束");
    check(parser.result().stop_reason == "stop", "truncated: OpenAI finish_reason 生效");
  }
  {
    AnthropicStreamParser parser;
    parser.feed(
        "event: message_start\n"
        R"(data: {"type":"message_start","message":{"id":"msg_1","role":"assistant","content":[],"usage":{"input_tokens":1,"output_tokens":0}}})"
        "\n\n");
    check(throws(parser), "truncated: Anthropic 无 message_stop 报错");
  }
  {
    pi::provider::GoogleStreamParser parser;
    parser.feed(R"(data: {"candidates":[{"content":{"parts":[{"text":"半"}]},"index":0}]})" "\n\n");
    check(throws(parser), "truncated: Gemini 无 finishReason 报错");
  }
  {
    pi::provider::ResponsesStreamParser parser;
    parser.feed(R"(data: {"type":"response.output_text.delta","delta":"半"})" "\n\n");
    check(throws(parser), "truncated: Responses 无 response.completed 报错");
  }
}

void test_openai_request() {
  Config config;
  config.model = "deepseek-flash";

  ChatRequest request;
  request.thinking = false;
  request.max_tokens = 64;
  request.messages = {user_text("你好")};

  const Json body = pi::provider::build_openai_body(config, request);
  check(body["model"] == "deepseek-flash", "openai body: model");
  check(body["stream"] == true, "openai body: stream");
  check(body["thinking"]["type"] == "disabled", "openai body: thinking disabled");
  check(!body.contains("reasoning_effort"), "openai body: 非 thinking 不发 effort");
  check(body["max_tokens"] == 64, "openai body: max_tokens");
  check(body["messages"].size() == 1, "openai body: 消息数量");

  Json assistant = Json::parse(R"({
    "role":"assistant",
    "content":[
      {"type":"thinking","thinking":"想一想","thinkingSignature":"reasoning_content"},
      {"type":"text","text":"我来查"},
      {"type":"toolCall","id":"call_1","name":"get_weather","arguments":{"city":"北京"}}
    ]
  })");
  const Json converted = pi::provider::to_openai_message(assistant);
  check(converted["role"] == "assistant", "openai msg: assistant");
  check(converted["content"] == "我来查", "openai msg: text");
  check(converted["reasoning_content"] == "想一想", "openai msg: reasoning_content");
  check(converted["tool_calls"][0]["id"] == "call_1", "openai msg: tool id");
  check(converted["tool_calls"][0]["function"]["arguments"] == R"({"city":"北京"})",
        "openai msg: 工具参数序列化");

  Json tool_result = Json::parse(R"({
    "role":"toolResult","toolCallId":"call_1","toolName":"get_weather",
    "content":[{"type":"text","text":"晴 25 度"}],"isError":false
  })");
  const Json converted_result = pi::provider::to_openai_message(tool_result);
  check(converted_result["role"] == "tool", "openai msg: toolResult → tool");
  check(converted_result["tool_call_id"] == "call_1", "openai msg: tool_call_id");
  check(converted_result["content"] == "晴 25 度", "openai msg: 工具结果文本");

  request.thinking = true;
  request.effort = "max";
  const Json thinking_body = pi::provider::build_openai_body(config, request);
  check(thinking_body["thinking"]["type"] == "enabled", "openai body: thinking enabled");
  check(thinking_body["reasoning_effort"] == "max", "openai body: reasoning_effort");

  Config compat = config;
  compat.max_tokens_field = "max_completion_tokens";
  compat.thinking_format = "openai";
  compat.supports_reasoning_effort = false;
  compat.requires_reasoning_content = true;
  const Json compat_body = pi::provider::build_openai_body(compat, request);
  check(compat_body["max_completion_tokens"] == 64, "openai compat: maxTokensField");
  check(!compat_body.contains("max_tokens"), "openai compat: 不写 max_tokens");
  check(!compat_body.contains("thinking"), "openai compat: 不写 thinking");
  check(!compat_body.contains("reasoning_effort"), "openai compat: 关闭 reasoning_effort");
  const Json empty_assistant = Json::parse(R"({"role":"assistant","content":[]})");
  const Json converted_empty = pi::provider::to_openai_message(empty_assistant, true);
  check(converted_empty["reasoning_content"] == "", "openai compat: 空 reasoning_content");

  compat.thinking_format = "deepseek";
  compat.supports_reasoning_effort = true;
  const Json deepseek_body = pi::provider::build_openai_body(compat, request);
  check(deepseek_body["thinking"]["type"] == "enabled", "openai compat: deepseek thinking");
  check(deepseek_body["reasoning_effort"] == "max", "openai compat: deepseek effort");

  compat.thinking_format = "openrouter";
  const Json openrouter_body = pi::provider::build_openai_body(compat, request);
  check(openrouter_body["reasoning"]["effort"] == "max", "openai compat: openrouter reasoning");

  Config sampling = config;
  sampling.sampling_params = Json{{"temperature", 0.3}, {"top_p", 0.8}};
  sampling.sampling_params_by_thinking_level =
      Json{{"high", Json{{"temperature", 0.9}}}};
  request.thinking_level = "high";
  const Json sampled = pi::provider::build_openai_body(sampling, request);
  check(near(sampled["temperature"].get<double>(), 0.9), "openai sampling: 级别覆盖");
  check(near(sampled["top_p"].get<double>(), 0.8), "openai sampling: 基础参数");

  check(body["stream_options"]["include_usage"] == true, "openai body: usage streaming");
  check(!body.contains("store"), "openai body: 默认不写 store");

  Config openai_like = config;
  openai_like.supports_store = true;
  openai_like.supports_developer_role = true;
  openai_like.supports_usage_in_streaming = false;
  openai_like.supports_strict_mode = true;
  openai_like.max_tokens_field = "max_completion_tokens";
  ChatRequest with_system = request;
  with_system.system = "系统";
  with_system.tools.push_back(
      pi::provider::ToolSpec{"t", "d", Json::parse(R"({"type":"object"})")});
  const Json extended = pi::provider::build_openai_body(openai_like, with_system);
  check(extended["messages"][0]["role"] == "developer", "openai compat: developer role");
  check(extended["store"] == false, "openai compat: store=false");
  check(!extended.contains("stream_options"), "openai compat: 关闭 usage streaming");
  check(extended["tools"][0]["function"]["strict"] == false, "openai compat: strict 字段");

  Config zai = config;
  zai.thinking_format = "zai";
  ChatRequest off = request;
  off.thinking = false;
  const Json zai_on = pi::provider::build_openai_body(zai, off);
  check(zai_on["thinking"]["type"] == "disabled", "openai compat: zai 关闭");
  ChatRequest zai_request = request;
  zai_request.thinking = true;
  zai_request.effort = "high";
  const Json zai_body = pi::provider::build_openai_body(zai, zai_request);
  check(zai_body["thinking"]["type"] == "enabled" &&
            zai_body["thinking"]["clear_thinking"] == false,
        "openai compat: zai thinking");
  check(zai_body["reasoning_effort"] == "high", "openai compat: zai effort");

  Config qwen = config;
  qwen.thinking_format = "qwen";
  check(pi::provider::build_openai_body(qwen, off)["enable_thinking"] == false,
        "openai compat: qwen 关闭");
  check(pi::provider::build_openai_body(qwen, zai_request)["enable_thinking"] == true,
        "openai compat: qwen 开启");

  Config together = config;
  together.thinking_format = "together";
  const Json together_body = pi::provider::build_openai_body(together, zai_request);
  check(together_body["reasoning"]["enabled"] == true, "openai compat: together reasoning");
  check(together_body["reasoning_effort"] == "high", "openai compat: together effort");

  Config ant_ling = config;
  ant_ling.thinking_format = "ant-ling";
  check(!pi::provider::build_openai_body(ant_ling, off).contains("reasoning"),
        "openai compat: ant-ling 关闭不写 reasoning");
  check(pi::provider::build_openai_body(ant_ling, zai_request)["reasoning"]["effort"] == "high",
        "openai compat: ant-ling effort");

  Config string_thinking = config;
  string_thinking.thinking_format = "string-thinking";
  check(pi::provider::build_openai_body(string_thinking, zai_request)["thinking"] == "high",
        "openai compat: string thinking");
  check(pi::provider::build_openai_body(string_thinking, off)["thinking"] == "none",
        "openai compat: string thinking 关闭");

  Config limited = config;
  limited.max_request_bytes = 16;
  bool limited_thrown = false;
  try {
    (void)pi::provider::build_openai_body(limited, request);
  } catch (const pi::provider::ProviderError&) {
    limited_thrown = true;
  }
  check(limited_thrown, "openai sampling: maxRequestBytes 超限");
}

void test_anthropic_request() {
  Config config;
  config.model = "deepseek-flash";

  ChatRequest request;
  request.max_tokens = 8192;
  request.thinking_level = "high";
  request.effort = "high";
  request.system = "你是助手";
  request.messages = {
      Json::parse(R"({"role":"system","content":[{"type":"text","text":"补充规则"}]})"),
      user_text("你好"),
  };

  const Json body = pi::provider::build_anthropic_body(config, request);
  check(body["system"] == "你是助手\n\n补充规则", "anthropic body: system 合并");
  check(body["messages"].size() == 1, "anthropic body: 跳过 system 消息");
  check(body["thinking"]["type"] == "enabled", "anthropic body: thinking");
  check(body["thinking"]["budget_tokens"] == 7168, "anthropic body: budget 给答案留空间");
  check(body["max_tokens"] == 8192, "anthropic body: max_tokens");
  check(!body.contains("output_config"), "anthropic body: 非 adaptive 不发 effort");

  Json assistant = Json::parse(R"({
    "role":"assistant",
    "content":[
      {"type":"thinking","thinking":"想一想","thinkingSignature":"sig-1"},
      {"type":"toolCall","id":"toolu_1","name":"get_weather","arguments":{"city":"北京"}}
    ]
  })");
  Json result1 = Json::parse(R"({
    "role":"toolResult","toolCallId":"toolu_1","toolName":"get_weather",
    "content":[{"type":"text","text":"晴"}],"isError":false
  })");
  Json result2 = Json::parse(R"({
    "role":"toolResult","toolCallId":"toolu_2","toolName":"get_time",
    "content":[{"type":"text","text":"12:00"}],"isError":true
  })");

  const Json messages = pi::provider::build_anthropic_messages({assistant, result1, result2});
  check(messages.size() == 2, "anthropic: 连续 toolResult 合并为一条 user");
  ChatRequest cached = request;
  cached.messages.push_back(assistant);
  cached.messages.push_back(result1);
  cached.tools.push_back(pi::provider::ToolSpec{
      "get_weather", "天气", Json::parse(R"({"type":"object","properties":{}})")});
  cached.cache_retention = pi::provider::CacheRetention::Short;
  const Json cached_body = pi::provider::build_anthropic_body(config, cached);
  check(cached_body["system"].is_array(), "anthropic cache: system 变为数组");
  check(cached_body["system"][0]["cache_control"]["type"] == "ephemeral",
        "anthropic cache: system cache_control");
  check(!cached_body["system"][0]["cache_control"].contains("ttl"),
        "anthropic cache: short 无 ttl");
  check(cached_body["messages"].back()["content"].back().contains("cache_control"),
        "anthropic cache: 最后一条 user 消息");
  check(cached_body["tools"].back().contains("cache_control"), "anthropic cache: 最后一个工具");

  Config oauth = config;
  oauth.oauth_identity = true;
  const Json oauth_body = pi::provider::build_anthropic_body(oauth, request);
  check(oauth_body["system"].is_array() && oauth_body["system"].size() == 2,
        "anthropic oauth: system 两段");
  check(oauth_body["system"][0]["text"] ==
            "You are Claude Code, Anthropic's official CLI for Claude.",
        "anthropic oauth: Claude Code 身份");
  check(oauth_body["system"][1]["text"] == "你是助手\n\n补充规则",
        "anthropic oauth: 保留 system prompt");

  Config adaptive = config;
  adaptive.force_adaptive_thinking = true;
  const Json adaptive_body = pi::provider::build_anthropic_body(adaptive, request);
  check(adaptive_body["thinking"]["type"] == "adaptive", "anthropic compat: adaptive thinking");
  check(adaptive_body["thinking"]["display"] == "summarized",
        "anthropic compat: adaptive display");
  check(!adaptive_body["thinking"].contains("budget_tokens"),
        "anthropic compat: adaptive 无 budget");
  check(adaptive_body["output_config"]["effort"] == "high",
        "anthropic compat: adaptive effort");

  ChatRequest with_temp = request;
  with_temp.thinking = false;
  with_temp.temperature = 0.4;
  Config temp_config;
  const Json temp_body = pi::provider::build_anthropic_body(temp_config, with_temp);
  check(near(temp_body["temperature"].get<double>(), 0.4), "anthropic compat: temperature");
  temp_config.supports_temperature = false;
  check(!pi::provider::build_anthropic_body(temp_config, with_temp).contains("temperature"),
        "anthropic compat: 不支持 temperature");
  ChatRequest thinking_temp = request;
  thinking_temp.temperature = 0.4;
  check(!pi::provider::build_anthropic_body(config, thinking_temp).contains("temperature"),
        "anthropic compat: thinking 时不发 temperature");

  // 默认 max_tokens 与各 thinking 级别的预算。
  ChatRequest defaults;
  defaults.messages = {user_text("hi")};
  const Json default_body = pi::provider::build_anthropic_body(config, defaults);
  check(default_body["max_tokens"] == 16384, "anthropic body: 默认 max_tokens");
  check(default_body["thinking"]["budget_tokens"] == 15360,
        "anthropic body: high 预算受 max_tokens 约束");

  ChatRequest low = request;
  low.thinking_level = "low";
  low.max_tokens = 32000;
  check(pi::provider::build_anthropic_body(config, low)["thinking"]["budget_tokens"] == 2048,
        "anthropic body: low 预算");

  ChatRequest tight = request;
  tight.max_tokens = 2048;
  const Json tight_body = pi::provider::build_anthropic_body(config, tight);
  check(tight_body["max_tokens"] == 2048 && tight_body["thinking"]["budget_tokens"] == 1024,
        "anthropic body: 最小预算");

  ChatRequest tiny = request;
  tiny.max_tokens = 1;
  const Json tiny_body = pi::provider::build_anthropic_body(config, tiny);
  check(tiny_body["max_tokens"] == 2048 && tiny_body["thinking"]["budget_tokens"] == 1024,
        "anthropic body: max_tokens 过小时抬到可思考下限");

  cached.cache_retention = pi::provider::CacheRetention::Long;
  const Json long_body = pi::provider::build_anthropic_body(config, cached);
  check(long_body["system"][0]["cache_control"]["ttl"] == "1h", "anthropic cache: long ttl");

  cached.cache_retention = pi::provider::CacheRetention::None;
  const Json uncached_body = pi::provider::build_anthropic_body(config, cached);
  check(uncached_body["system"].is_string(), "anthropic cache: none 保持字符串 system");
  check(!uncached_body["messages"].back()["content"].back().contains("cache_control"),
        "anthropic cache: none 无 message cache_control");
  if (messages.size() == 2) {
    check(messages[0]["content"][0]["type"] == "thinking", "anthropic: thinking 块");
    check(messages[0]["content"][0]["signature"] == "sig-1", "anthropic: thinking 签名");
    check(messages[0]["content"][1]["type"] == "tool_use", "anthropic: tool_use 块");
    check(messages[1]["role"] == "user", "anthropic: tool_result 使用 user 角色");
    check(messages[1]["content"].size() == 2, "anthropic: 两个 tool_result");
    check(messages[1]["content"][1]["is_error"] == true, "anthropic: is_error");
  }
}

std::string anthropic_thread_stream(const std::string& id, const std::string& text) {
  return "event: message_start\n"
         R"(data: {"type":"message_start","message":{"id":")" + id +
         R"(","type":"message","role":"assistant","model":"claude-test","content":[],"usage":{"input_tokens":10,"cache_creation_input_tokens":0,"cache_read_input_tokens":0,"output_tokens":0}}})"
         "\n\n"
         "event: content_block_start\n"
         R"(data: {"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}})"
         "\n\n"
         "event: content_block_delta\n"
         R"(data: {"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")" +
         text +
         R"("}})"
         "\n\n"
         "event: content_block_stop\n"
         R"(data: {"type":"content_block_stop","index":0})"
         "\n\n"
         "event: message_delta\n"
         R"(data: {"type":"message_delta","delta":{"stop_reason":"end_turn"},"usage":{"output_tokens":5}})"
         "\n\n"
         "event: message_stop\n"
         R"(data: {"type":"message_stop"})"
         "\n\n";
}

Json http_json_body(const std::string& raw) {
  const std::size_t split = raw.find("\r\n\r\n");
  if (split == std::string::npos) {
    return Json::object();
  }
  return Json::parse(raw.substr(split + 4), nullptr, false);
}

void test_anthropic_threads() {
  LocalHttpServer server({{200, anthropic_thread_stream("msg_1", "first"), {}},
                          {200, anthropic_thread_stream("msg_2", "second"), {}}});
  Config config;
  config.base_url = "http://127.0.0.1:" + std::to_string(server.port());
  config.api_key = "test-key";
  config.model = "claude-test";
  config.provider = "anthropic";
  config.supports_message_threads = true;
  config.threads = std::make_shared<pi::provider::ThreadState>();
  config.max_retries = 0;
  auto provider = pi::provider::make_anthropic_provider(config);

  ChatRequest first;
  first.session_id = "session-1";
  first.thinking = false;
  first.max_tokens = 2048;
  first.system = "SYS";
  first.messages = {user_text("hello")};
  first.extra_headers = {"X-Trace: abc"};
  first.tools.push_back(pi::provider::ToolSpec{
      "probe", "probe", Json::parse(R"({"type":"object","properties":{}})")});
  const auto reply1 = provider->chat(first);
  check(reply1.response_id == "msg_1", "threads: 第一次回复 id");

  const auto requests1 = server.requests();
  check(requests1.size() == 1, "threads: 第一次请求");
  Json body1 = requests1.empty() ? Json::object() : http_json_body(requests1[0]);
  check(body1["thread"]["type"] == "create", "threads: 首次 create");
  check(body1.contains("system") && body1.contains("tools"), "threads: 首次带 system/tools");
  check(requests1[0].find("anthropic-beta: message-threads-2026-08-12") !=
            std::string::npos,
        "threads: beta 头");
  check(requests1[0].find("X-Trace: abc") != std::string::npos,
        "headers: extra_headers 透传");

  ChatRequest second;
  second.session_id = "session-1";
  second.thinking = false;
  second.max_tokens = 2048;
  second.system = "SYS";
  second.tools = first.tools;
  second.messages = first.messages;
  Json assistant = Json::object();
  assistant["role"] = "assistant";
  assistant["content"] = Json::array({Json{{"type", "text"}, {"text", "first"}}});
  second.messages.push_back(assistant);
  second.messages.push_back(user_text("again"));
  const auto reply2 = provider->chat(second);
  check(reply2.response_id == "msg_2", "threads: 第二次回复 id");

  const auto requests2 = server.requests();
  check(requests2.size() == 2, "threads: 第二次请求");
  Json body2 = requests2.size() < 2 ? Json::object() : http_json_body(requests2[1]);
  check(body2["thread"]["type"] == "continue", "threads: 第二次 continue");
  check(body2["thread"]["previous_message_id"] == "msg_1", "threads: continue 引用上一条回复");
  check(!body2.contains("system") && !body2.contains("tools"), "threads: continue 省略 system/tools");
  check(body2["messages"].size() == 1 &&
            body2["messages"][0]["content"][0]["text"] == "again",
        "threads: continue 只发新消息");
}

void test_anthropic_thread_fallback() {
  LocalHttpServer server(
      {{400,
        R"({"type":"error","error":{"type":"invalid_request_error","message":"gone","details":{"error_code":"thread_not_found"}}})",
        {}},
       {200, anthropic_thread_stream("msg_2", "ok"), {}}});
  Config config;
  config.base_url = "http://127.0.0.1:" + std::to_string(server.port());
  config.api_key = "test-key";
  config.model = "claude-test";
  config.provider = "anthropic";
  config.supports_message_threads = true;
  config.threads = std::make_shared<pi::provider::ThreadState>();
  config.max_retries = 0;
  auto provider = pi::provider::make_anthropic_provider(config);

  ChatRequest request;
  request.session_id = "session-2";
  request.thinking = false;
  request.max_tokens = 1024;
  request.messages = {user_text("hello")};
  const auto reply = provider->chat(request);
  check(reply.text == "ok", "thread fallback: 重发成功");

  const auto requests = server.requests();
  check(requests.size() == 2, "thread fallback: 两次请求");
  if (requests.size() == 2) {
    check(http_json_body(requests[0])["thread"]["type"] == "create",
          "thread fallback: 首次 create");
    check(http_json_body(requests[1])["thread"]["type"] == "create",
          "thread fallback: 失败后新建 thread");
  }
}

void test_session_message() {
  pi::provider::ChatResult result;
  result.text = "答案";
  result.thinking = "推理";
  result.thinking_signature = "sig";
  result.stop_reason = "toolUse";
  result.response_id = "resp-1";
  result.model = "deepseek-flash";
  result.provider = "deepseek";
  result.api = "openai-completions";
  result.usage.input_tokens = 10;
  result.usage.output_tokens = 3;
  result.usage.cache_read_tokens = 2;
  result.usage.total_tokens = 15;
  result.usage.cost_input = 0.001;
  result.usage.cost_output = 0.002;
  result.usage.cost = 0.003;

  pi::provider::ToolCall call;
  call.index = 0;
  call.id = "call_1";
  call.name = "get_weather";
  call.arguments = R"({"city":"北京"})";
  result.tool_calls.push_back(call);

  const Json message = result.to_session_message(123456);
  check(message["role"] == "assistant", "session msg: role");
  check(message["content"].size() == 3, "session msg: thinking/text/toolCall");
  check(message["content"][0]["thinkingSignature"] == "sig", "session msg: thinking 签名");
  check(message["content"][2]["arguments"]["city"] == "北京", "session msg: 参数为对象");
  check(message["usage"]["input"] == 10, "session msg: input");
  check(message["usage"]["cacheRead"] == 2, "session msg: cacheRead");
  check(message["usage"]["totalTokens"] == 15, "session msg: totalTokens");
  check(message["usage"]["cost"]["input"] == 0.001, "session msg: cost input");
  check(message["usage"]["cost"]["total"] == 0.003, "session msg: cost total");
  check(message["stopReason"] == "toolUse", "session msg: stopReason");
  check(message["timestamp"] == 123456, "session msg: timestamp");

  // 参数不是合法 JSON 时保留原文，工具层可据此报错。
  pi::provider::ToolCall broken;
  broken.arguments = "{not json";
  check(broken.parsed_arguments().contains("__raw"), "session msg: 坏参数保留原文");
}

void test_tool_result_images() {
  Config config;
  config.api_key = "k";
  config.model = "m";

  Json tool_result = Json::object();
  tool_result["role"] = "toolResult";
  tool_result["toolCallId"] = "call_1";
  tool_result["toolName"] = "read";
  tool_result["content"] =
      Json::array({Json{{"type", "text"}, {"text", "[image: image/png, 10 bytes]"}},
                   Json{{"type", "image"}, {"mimeType", "image/png"}, {"data", "aGVsbG8="}}});
  tool_result["isError"] = false;

  ChatRequest request;
  request.messages = {tool_result};

  const Json openai = pi::provider::build_openai_body(config, request);
  check(openai["messages"][0]["content"].get<std::string>().find("[image: image/png") !=
            std::string::npos,
        "image tool: openai 占位");

  const Json anthropic = pi::provider::build_anthropic_body(config, request);
  check(anthropic["messages"][0]["content"][0]["content"].size() == 2,
        "image tool: anthropic image block");
  check(anthropic["messages"][0]["content"][0]["content"][1]["type"] == "image",
        "image tool: anthropic type");

  const Json google = pi::provider::build_google_body(config, request);
  check(google.dump().find("[image: image/png") != std::string::npos, "image tool: google 占位");

  const Json bedrock = pi::provider::build_bedrock_body(request);
  check(bedrock["messages"][0]["content"][0]["toolResult"]["content"].size() == 2,
        "image tool: bedrock image");
  check(bedrock["messages"][0]["content"][0]["toolResult"]["content"][1].contains("image"),
        "image tool: bedrock type");

  const Json responses = pi::provider::build_responses_body(config, request);
  check(responses.dump().find("[image: image/png") != std::string::npos,
        "image tool: responses 占位");
}

void test_empty_assistant_replay() {
  Config config;
  config.api_key = "k";
  config.model = "m";

  ChatRequest request;
  request.messages = {
      Json{{"role", "user"}, {"content", Json::array({Json{{"type", "text"}, {"text", "hi"}}})}},
      // 真实 pi 会话中失败/中止轮次可能留下空 assistant。
      Json{{"role", "assistant"},
           {"content", Json::array()},
           {"stopReason", "error"},
           {"errorMessage", "Invalid URL"}},
      Json{{"role", "user"}, {"content", Json::array({Json{{"type", "text"}, {"text", "again"}}})}},
  };

  const Json openai = pi::provider::build_openai_body(config, request);
  check(openai["messages"].size() == 2, "empty assistant: openai 跳过空 assistant");

  const Json anthropic = pi::provider::build_anthropic_body(config, request);
  check(anthropic["messages"].size() == 2, "empty assistant: anthropic 跳过空 assistant");

  const Json responses = pi::provider::build_responses_body(config, request);
  check(responses["input"].size() == 2, "empty assistant: responses 跳过空 assistant");

  const Json google = pi::provider::build_google_body(config, request);
  check(google["contents"].size() == 2, "empty assistant: google 跳过空 assistant");

  const Json bedrock = pi::provider::build_bedrock_body(request);
  check(bedrock["messages"].size() == 2, "empty assistant: bedrock 跳过空 assistant");

  // 只有 toolCall、没有文本的 assistant 必须保留。
  ChatRequest with_tool = request;
  with_tool.messages[1]["content"] = Json::array({Json{{"type", "toolCall"},
                                                       {"id", "call_1"},
                                                       {"name", "get_weather"},
                                                       {"arguments", Json::object()}}});
  const Json openai_tool = pi::provider::build_openai_body(config, with_tool);
  check(openai_tool["messages"].size() == 3, "empty assistant: toolCall 消息保留");
  check(openai_tool["messages"][1].contains("tool_calls"), "empty assistant: tool_calls 保留");
}

void test_new_providers_http() {
  Config config;
  config.api_key = "k";
  config.timeout_ms = 5000;
  config.max_retries = 0;

  {
    LocalHttpServer server({HttpReply{200, kGoogleStream, ""}});
    config.base_url = "http://127.0.0.1:" + std::to_string(server.port());
    config.model = "gemini-2.5-pro";
    auto provider = pi::provider::make_google_provider(config);
    ChatRequest request;
    request.messages.push_back(user_text("hi"));
    request.thinking = false;
    request.effort.clear();
    const auto result = provider->chat(request);
    check(result.text == "你好", "google http: 文本");
    check(result.tool_calls.size() == 1, "google http: tool call");
    check(result.stop_reason == "toolUse", "google http: stop reason");
  }

  {
    LocalHttpServer server({HttpReply{200, kResponsesStream, ""}});
    config.base_url = "http://127.0.0.1:" + std::to_string(server.port());
    config.model = "gpt-test";
    auto provider = pi::provider::make_responses_provider(config);
    ChatRequest request;
    request.messages.push_back(user_text("hi"));
    request.thinking = false;
    request.effort.clear();
    const auto result = provider->chat(request);
    check(result.text == "你好", "responses http: 文本");
    check(result.tool_calls.size() == 1, "responses http: tool call");
    check(result.tool_calls[0].id == "call_1", "responses http: call id");
  }
}

class FixedProvider final : public pi::provider::Provider {
public:
  FixedProvider(pi::provider::Api api, std::string text) : api_(api), text_(std::move(text)) {}

  [[nodiscard]] pi::provider::Api api() const noexcept override { return api_; }

  pi::provider::ChatResult chat(const ChatRequest&, const pi::provider::EventCallback&,
                                const std::atomic_bool*) override {
    pi::provider::ChatResult result;
    result.text = text_;
    result.stop_reason = "stop";
    return result;
  }

private:
  pi::provider::Api api_;
  std::string text_;
};

class FailingProvider final : public pi::provider::Provider {
public:
  explicit FailingProvider(pi::provider::ErrorKind kind = pi::provider::ErrorKind::RateLimit)
      : kind_(kind) {}

  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }
  pi::provider::ChatResult chat(const ChatRequest&, const pi::provider::EventCallback&,
                                const std::atomic_bool*) override {
    ++calls;
    throw pi::provider::ProviderError{kind_, "provider down", 429};
  }

  int calls = 0;

private:
  pi::provider::ErrorKind kind_;
};

void test_relay_provider() {
  auto first = std::make_shared<FixedProvider>(pi::provider::Api::OpenAiCompletions, "one");
  pi::provider::RelayProvider relay(first);
  check(relay.api() == pi::provider::Api::OpenAiCompletions, "relay: 初始 api");
  ChatRequest request;
  check(relay.chat(request).text == "one", "relay: 初始 provider");

  relay.set(std::make_shared<FixedProvider>(pi::provider::Api::AnthropicMessages, "two"));
  check(relay.api() == pi::provider::Api::AnthropicMessages, "relay: 切换 api");
  check(relay.chat(request).text == "two", "relay: 切换 provider");

  std::size_t fallback_index = 0;
  std::string fallback_reason;
  relay.set_fallback_callback([&](std::size_t index, const std::string& reason) {
    fallback_index = index;
    fallback_reason = reason;
  });
  auto failing = std::make_shared<FailingProvider>();
  const auto generation_before = relay.generation();
  relay.set_chain({failing,
                   std::make_shared<FixedProvider>(pi::provider::Api::OpenAiCompletions, "三")});
  check(relay.generation() > generation_before, "relay: 切换链递增 generation");
  check(relay.chat(request).text == "三", "relay: fallback 链");
  check(fallback_index == 1 && fallback_reason == "provider down", "relay: fallback 回调");

  // 冷却期内跳过失败 provider，不再重复等待。
  auto cooling = std::make_shared<FailingProvider>();
  pi::provider::RelayProvider cooled(cooling);
  cooled.set_cooldown_ms(60000);
  cooled.set_chain({cooling,
                    std::make_shared<FixedProvider>(pi::provider::Api::OpenAiCompletions, "四")});
  check(cooled.chat(request).text == "四", "relay: 冷却首次失败切换到 fallback");
  check(cooling->calls == 1, "relay: 首次尝试");
  check(cooled.chat(request).text == "四", "relay: 冷却期直接使用 fallback");
  check(cooling->calls == 1, "relay: 冷却期跳过失败 provider");
  cooled.set_cooldown_ms(0);
  check(cooled.chat(request).text == "四", "relay: 关闭冷却后重试");
  check(cooling->calls == 2, "relay: 关闭冷却后重新尝试");

  // 全部冷却时探测最早恢复的 provider（不能直接失败）。
  auto only = std::make_shared<FailingProvider>();
  pi::provider::RelayProvider probe(only);
  probe.set_cooldown_ms(60000);
  probe.set_chain({only});
  int probe_failures = 0;
  for (int attempt = 0; attempt < 2; ++attempt) {
    try {
      probe.chat(request);
    } catch (const pi::provider::ProviderError&) {
      ++probe_failures;
    }
  }
  check(probe_failures == 2 && only->calls == 2, "relay: 全部冷却时探测最小恢复项");

  // Aborted 不触发 fallback。
  auto aborted = std::make_shared<FailingProvider>(pi::provider::ErrorKind::Aborted);
  pi::provider::RelayProvider aborted_relay(aborted);
  aborted_relay.set_chain(
      {aborted, std::make_shared<FixedProvider>(pi::provider::Api::OpenAiCompletions, "五")});
  bool aborted_thrown = false;
  try {
    aborted_relay.chat(request);
  } catch (const pi::provider::ProviderError& error) {
    aborted_thrown = error.kind == pi::provider::ErrorKind::Aborted;
  }
  check(aborted_thrown && aborted->calls == 1, "relay: Aborted 不切换 fallback");
}

std::string be32(std::uint32_t value) {
  std::string out(4, '\0');
  out[0] = static_cast<char>((value >> 24) & 0xFF);
  out[1] = static_cast<char>((value >> 16) & 0xFF);
  out[2] = static_cast<char>((value >> 8) & 0xFF);
  out[3] = static_cast<char>(value & 0xFF);
  return out;
}

std::string bedrock_frame(const std::string& event_type, const std::string& payload) {
  std::string headers;
  const std::string name = ":event-type";
  headers.push_back(static_cast<char>(name.size()));
  headers += name;
  headers.push_back(static_cast<char>(7));
  headers += std::string(1, static_cast<char>((event_type.size() >> 8) & 0xFF)) +
             std::string(1, static_cast<char>(event_type.size() & 0xFF));
  headers += event_type;
  const std::uint32_t total = 12 + static_cast<std::uint32_t>(headers.size() + payload.size() + 4);
  std::string frame;
  frame += be32(total);
  frame += be32(static_cast<std::uint32_t>(headers.size()));
  frame += be32(0);
  frame += headers;
  frame += payload;
  frame += be32(0);
  return frame;
}

void test_openai_response_callback() {
  LocalHttpServer server({HttpReply{200, kOpenAiStream, "X-RateLimit-Remaining: 9\r\n"}});
  Config config;
  config.base_url = "http://127.0.0.1:" + std::to_string(server.port()) + "/v1";
  config.api_key = "key";
  config.model = "test-model";
  config.provider = "test";
  config.timeout_ms = 5000;
  config.max_retries = 0;
  long status = 0;
  std::string remaining;
  config.on_response = [&](long code,
                           const std::vector<std::pair<std::string, std::string>>& headers) {
    status = code;
    for (const auto& [name, value] : headers) {
      if (name == "x-ratelimit-remaining") {
        remaining = value;
      }
    }
  };
  auto provider = pi::provider::make_openai_provider(config);
  ChatRequest request;
  request.messages.push_back(user_text("hi"));
  const auto result = provider->chat(request);
  check(result.text == "你好", "openai callback: 文本");
  check(status == 200 && remaining == "9", "openai callback: 状态与响应头");
}

void test_azure_http() {
  Config config;
  config.api_key = "azkey";
  config.timeout_ms = 5000;
  config.max_retries = 0;
  config.model = "deployment-1";
  config.provider = "azure";

  {
    LocalHttpServer server({HttpReply{200, kOpenAiStream, ""}});
    config.base_url = "http://127.0.0.1:" + std::to_string(server.port()) + "/openai/v1";
    auto provider = pi::provider::make_azure_completions_provider(config);
    ChatRequest request;
    request.messages.push_back(user_text("hi"));
    request.thinking = false;
    request.effort.clear();
    const auto result = provider->chat(request);
    check(result.text == "你好", "azure completions: 文本");
    check(result.api == "azure-openai-completions", "azure completions: api");
    const std::string raw = server.last_request();
    check(raw.find("api-key: azkey") != std::string::npos, "azure completions: api-key");
    check(raw.find("/openai/v1/chat/completions?api-version=v1") != std::string::npos,
          "azure completions: url");
  }

  {
    LocalHttpServer server({HttpReply{200, kResponsesStream, ""}});
    config.base_url = "http://127.0.0.1:" + std::to_string(server.port()) + "/openai/v1";
    auto provider = pi::provider::make_azure_responses_provider(config);
    ChatRequest request;
    request.messages.push_back(user_text("hi"));
    request.thinking = false;
    request.effort.clear();
    const auto result = provider->chat(request);
    check(result.text == "你好", "azure responses: 文本");
    check(result.api == "azure-openai-responses", "azure responses: api");
    const std::string raw = server.last_request();
    check(raw.find("api-key: azkey") != std::string::npos, "azure responses: api-key");
    check(raw.find("/openai/v1/responses?api-version=v1") != std::string::npos,
          "azure responses: url");
  }
}

void test_bedrock_http() {
  std::string stream;
  stream += bedrock_frame("messageStart", R"({"role":"assistant"})");
  stream += bedrock_frame("contentBlockDelta",
                          R"({"contentBlockIndex":0,"delta":{"text":"bedrock ok"}})");
  stream += bedrock_frame("messageStop", R"({"stopReason":"end_turn"})");

  LocalHttpServer server(
      {HttpReply{200, stream, "Content-Type: application/vnd.amazon.eventstream\r\n"}});
  Config config;
  config.base_url = "http://127.0.0.1:" + std::to_string(server.port());
  config.model = "test-model";
  config.provider = "amazon-bedrock";
  config.region = "us-east-1";
  config.aws_access_key = "AKIDEXAMPLE";
  config.aws_secret_key = "secret";
  config.timeout_ms = 5000;
  config.max_retries = 0;

  auto provider = pi::provider::make_bedrock_provider(config);
  ChatRequest request;
  request.messages.push_back(user_text("hi"));
  request.thinking = false;
  request.effort.clear();

  const auto result = provider->chat(request);
  check(result.text == "bedrock ok", "bedrock: 文本");
  check(result.api == "bedrock-converse-stream", "bedrock: api");
  const std::string raw = server.last_request();
  check(raw.find("/model/test-model/converse-stream") != std::string::npos, "bedrock: url");
  check(raw.find("Authorization: AWS4-HMAC-SHA256") != std::string::npos, "bedrock: sigv4");
}

void test_retry_helpers() {
  using pi::provider::HttpResponse;
  using pi::provider::is_retryable_response;
  using pi::provider::retry_delay_ms;

  HttpResponse response;
  response.status = 429;
  response.retry_after_ms = 123;
  check(is_retryable_response(response), "retry: 429 可重试");
  check(retry_delay_ms(response, 0, 60000) == 123, "retry: 尊重 Retry-After");

  response.delivered = true;
  check(!is_retryable_response(response), "retry: 已交付不重试");

  response.delivered = false;
  response.status = 400;
  check(!is_retryable_response(response), "retry: 400 不重试");

  response.status = 0;
  response.error = "timeout";
  check(is_retryable_response(response), "retry: 网络错误可重试");
}

void test_provider_retry() {
  Config config;
  config.api_key = "k";
  config.model = "m";
  config.timeout_ms = 5000;
  config.max_retries = 2;
  config.max_retry_delay_ms = 1000;

  {
    LocalHttpServer server(
        {HttpReply{429, "", "Retry-After: 0\r\n"}, HttpReply{200, kOpenAiStream, ""}});
    config.base_url = "http://127.0.0.1:" + std::to_string(server.port());
    auto provider = pi::provider::make_openai_provider(config);

    ChatRequest request;
    request.messages.push_back(user_text("hi"));
    request.thinking = false;
    request.effort.clear();

    const auto result = provider->chat(request);
    check(result.text == "你好", "retry: 429 后成功");
    check(server.request_count() == 2, "retry: 共请求两次");
  }

  {
    LocalHttpServer server({HttpReply{400, "bad request", ""}});
    config.base_url = "http://127.0.0.1:" + std::to_string(server.port());
    auto provider = pi::provider::make_openai_provider(config);

    ChatRequest request;
    request.messages.push_back(user_text("hi"));
    bool threw = false;
    try {
      (void)provider->chat(request);
    } catch (const std::exception&) {
      threw = true;
    }
    check(threw, "retry: 400 直接失败");
    check(server.request_count() == 1, "retry: 400 只请求一次");
  }
}

void test_live() try {
  const char* key = std::getenv("DEEPSEEK_API_KEY");
  const char* enabled = std::getenv("PITH_LIVE_TESTS");
  if (key == nullptr || *key == '\0' || enabled == nullptr || std::string_view{enabled} != "1") {
    std::printf("SKIP: 未设置 DEEPSEEK_API_KEY 或 PITH_LIVE_TESTS=1，跳过真实 API 测试\n");
    return;
  }

  Config config;
  config.api_key = key;
  config.model = "deepseek-flash";
  config.timeout_ms = 180000;

  // 1) OpenAI 兼容：纯文本
  {
    ChatRequest request;
    request.thinking = false;
    request.max_tokens = 64;
    request.messages = {user_text("只回复两个字：你好")};

    auto provider = pi::provider::make_openai_provider(config);
    const auto start = std::chrono::steady_clock::now();
    const auto result = provider->chat(request);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    std::printf("live openai 文本（%lld ms）：%s\n", static_cast<long long>(ms),
                result.text.c_str());
    check(!result.text.empty(), "live openai: 文本非空");
    check(result.usage.total_tokens > 0, "live openai: usage");
    check(result.stop_reason == "stop", "live openai: stop 原因");
  }

  // 2) OpenAI 兼容：工具调用
  {
    ChatRequest request;
    request.thinking = false;
    request.max_tokens = 256;
    request.messages = {user_text("必须调用 get_weather 工具查询北京天气，不要直接回答。")};

    ToolSpec tool;
    tool.name = "get_weather";
    tool.description = "查询指定城市的天气";
    tool.parameters = Json::parse(
        R"({"type":"object","properties":{"city":{"type":"string","description":"城市名"}},"required":["city"]})");
    request.tools = {tool};

    auto provider = pi::provider::make_openai_provider(config);
    const auto result = provider->chat(request);
    check(result.has_tool_calls(), "live openai: 产生工具调用");
    if (result.has_tool_calls()) {
      check(result.tool_calls[0].name == "get_weather", "live openai: 工具名");
      check(result.tool_calls[0].parsed_arguments().contains("city"), "live openai: 工具参数");
      std::printf("live openai 工具：%s %s\n", result.tool_calls[0].name.c_str(),
                  result.tool_calls[0].arguments.c_str());
    }
  }

  // 3) Anthropic 兼容：thinking + 工具调用。
  // DeepSeek 的 key 不能用于 Anthropic 端点，必须单独提供 ANTHROPIC_API_KEY，
  // 否则真实 API 测试会以 404 中断（libc++abi 未捕获异常）。
  if (const char* anthropic_key = std::getenv("ANTHROPIC_API_KEY");
      anthropic_key != nullptr && *anthropic_key != '\0') {
    Config anthropic_config = config;
    anthropic_config.api_key = anthropic_key;
    if (const char* model = std::getenv("PITH_LIVE_ANTHROPIC_MODEL");
        model != nullptr && *model != '\0') {
      anthropic_config.model = model;
    } else {
      anthropic_config.model = "claude-sonnet-4-5-20250929";
    }

    ChatRequest request;
    request.thinking = true;
    request.effort = "low";
    request.max_tokens = 512;
    request.messages = {user_text("必须调用 get_weather 工具查询上海天气，不要直接回答。")};

    ToolSpec tool;
    tool.name = "get_weather";
    tool.description = "查询指定城市的天气";
    tool.parameters = Json::parse(
        R"({"type":"object","properties":{"city":{"type":"string","description":"城市名"}},"required":["city"]})");
    request.tools = {tool};

    auto provider = pi::provider::make_anthropic_provider(anthropic_config);
    const auto result = provider->chat(request);
    check(result.has_tool_calls(), "live anthropic: 产生工具调用");
    check(!result.thinking.empty(), "live anthropic: thinking 非空");
    check(!result.thinking_signature.empty(), "live anthropic: thinking 签名");
    if (result.has_tool_calls()) {
      check(result.tool_calls[0].name == "get_weather", "live anthropic: 工具名");
      check(result.tool_calls[0].parsed_arguments().contains("city"), "live anthropic: 工具参数");
    }
    std::printf("live anthropic：thinking=%zu 字节, 工具=%s %s\n", result.thinking.size(),
                result.tool_calls.empty() ? "-" : result.tool_calls[0].name.c_str(),
                result.tool_calls.empty() ? "-" : result.tool_calls[0].arguments.c_str());
  } else {
    std::printf("SKIP: 未设置 ANTHROPIC_API_KEY，跳过 Anthropic 真实 API 测试\n");
  }
} catch (const std::exception& error) {
  std::fprintf(stderr, "live: 真实 API 测试异常: %s\n", error.what());
  check(false, "live: 真实 API 调用未抛未捕获异常");
}

} // namespace

void test_stream_batcher() {
  const pi::provider::ProviderStreamInfo info{"p", "m", "openai-completions"};
  std::vector<std::pair<pi::provider::ProviderStreamInfo, pi::provider::StreamEvent>> out;
  pi::provider::StreamEventBatcher batcher(
      [&](const pi::provider::ProviderStreamInfo& i, const pi::provider::StreamEvent& e) {
        out.emplace_back(i, e);
      },
      60000, 1024);

  for (const char* text : {"a", "b", "c"}) {
    pi::provider::StreamEvent event;
    event.kind = pi::provider::StreamEvent::Kind::TextDelta;
    event.text = text;
    batcher.push(info, event);
  }
  check(out.empty(), "batcher: 文本聚合未立即发送");
  batcher.flush();
  check(out.size() == 1 && out[0].second.text == "abc", "batcher: 文本合并");

  out.clear();
  pi::provider::StreamEvent stop;
  stop.kind = pi::provider::StreamEvent::Kind::Stop;
  stop.stop_reason = "stop";
  batcher.push(info, stop);
  check(out.size() == 1 && out[0].second.kind == pi::provider::StreamEvent::Kind::Stop,
        "batcher: stop 立即透传");

  out.clear();
  pi::provider::StreamEvent thinking;
  thinking.kind = pi::provider::StreamEvent::Kind::ThinkingDelta;
  thinking.text = "t1";
  batcher.push(info, thinking);
  pi::provider::StreamEvent text;
  text.kind = pi::provider::StreamEvent::Kind::TextDelta;
  text.text = "x";
  batcher.push(info, text);
  batcher.flush();
  check(out.size() == 2 &&
            out[0].second.kind == pi::provider::StreamEvent::Kind::ThinkingDelta &&
            out[1].second.kind == pi::provider::StreamEvent::Kind::TextDelta,
        "batcher: 类型切换先 flush");

  out.clear();
  pi::provider::StreamEvent tool1;
  tool1.kind = pi::provider::StreamEvent::Kind::ToolCallDelta;
  tool1.tool_index = 0;
  tool1.tool_id = "t1";
  tool1.tool_name = "probe";
  tool1.arguments_delta = R"({"a")";
  pi::provider::StreamEvent tool2 = tool1;
  tool2.arguments_delta = ":1}";
  batcher.push(info, tool1);
  batcher.push(info, tool2);
  batcher.flush();
  check(out.size() == 1 && out[0].second.arguments_delta == R"({"a":1})" &&
            out[0].second.tool_name == "probe",
        "batcher: 工具增量合并");

  out.clear();
  pi::provider::StreamEventBatcher small(
      [&](const pi::provider::ProviderStreamInfo& i, const pi::provider::StreamEvent& e) {
        out.emplace_back(i, e);
      },
      60000, 3);
  pi::provider::StreamEvent chunk;
  chunk.kind = pi::provider::StreamEvent::Kind::TextDelta;
  chunk.text = "abcd";
  small.push(info, chunk);
  check(out.size() == 1 && out[0].second.text == "abcd", "batcher: 字符上限立即发送");

  out.clear();
  pi::provider::StreamEventBatcher timed(
      [&](const pi::provider::ProviderStreamInfo& i, const pi::provider::StreamEvent& e) {
        out.emplace_back(i, e);
      },
      1, 1024);
  pi::provider::StreamEvent first;
  first.kind = pi::provider::StreamEvent::Kind::TextDelta;
  first.text = "a";
  timed.push(info, first);
  std::this_thread::sleep_for(std::chrono::milliseconds(3));
  pi::provider::StreamEvent second;
  second.kind = pi::provider::StreamEvent::Kind::TextDelta;
  second.text = "b";
  timed.push(info, second);
  check(out.size() == 1 && out[0].second.text == "a", "batcher: 时间窗口 flush");
  timed.flush();
  check(out.size() == 2 && out[1].second.text == "b", "batcher: 窗口后剩余内容");
}

void test_stream_event_json() {
  const pi::provider::ProviderStreamInfo info{"deepseek", "deepseek-flash",
                                              "openai-completions"};
  pi::provider::StreamEvent delta;
  delta.kind = pi::provider::StreamEvent::Kind::TextDelta;
  delta.text = "你好";
  const pi::Json text_json = pi::provider::stream_event_to_json(info, delta);
  check(text_json.value("provider", "") == "deepseek", "stream_json: provider");
  check(text_json.value("api", "") == "openai-completions", "stream_json: api");
  check(text_json["data"].value("kind", "") == "textDelta", "stream_json: kind");
  check(text_json["data"].value("text", "") == "你好", "stream_json: text");

  pi::provider::StreamEvent stop;
  stop.kind = pi::provider::StreamEvent::Kind::Stop;
  stop.stop_reason = "toolUse";
  stop.usage.total_tokens = 12;
  const pi::Json stop_json = pi::provider::stream_event_to_json(info, stop);
  check(stop_json["data"].value("stopReason", "") == "toolUse", "stream_json: stop");
  check(stop_json["data"]["usage"].value("totalTokens", 0) == 12, "stream_json: usage");
  check(pi::provider::api_name(pi::provider::Api::AnthropicMessages) == "anthropic-messages",
        "stream_json: api_name");
}

void test_provider_error_classification() {
  LocalHttpServer server({HttpReply{429, "{}", "Retry-After: 7\r\n"}});
  Config config;
  config.base_url = "http://127.0.0.1:" + std::to_string(server.port()) + "/v1";
  config.api_key = "key";
  config.model = "m";
  config.provider = "p";
  config.timeout_ms = 5000;
  config.max_retries = 0;
  auto provider = pi::provider::make_openai_provider(config);
  ChatRequest request;
  request.messages.push_back(user_text("hi"));
  bool classified = false;
  try {
    provider->chat(request);
  } catch (const pi::provider::ProviderError& error) {
    classified = error.kind == pi::provider::ErrorKind::RateLimit && error.status == 429 &&
                 error.retry_after_ms.has_value() && *error.retry_after_ms == 7000;
  }
  check(classified, "provider error: 429 分类与 Retry-After");
}

void test_response_callback() {
  {
    LocalHttpServer server({{200, "ok", "X-Test: yes\r\nRetry-After: 2\r\n"}});
    long status = 0;
    std::string value;
    const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/x";
    const auto response = pi::provider::post_json_stream(
        url, {}, "{}", [](std::string_view) {}, 5000, nullptr,
        [&](long code, const std::vector<std::pair<std::string, std::string>>& headers) {
          status = code;
          for (const auto& [name, header_value] : headers) {
            if (name == "x-test") {
              value = header_value;
            }
          }
        });
    check(response.ok() && status == 200, "response_callback: 200 状态");
    check(value == "yes", "response_callback: 响应头");
  }
  {
    LocalHttpServer server({{429, "{}", "Retry-After: 1\r\n"}});
    long status = 0;
    const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/x";
    const auto response = pi::provider::post_json_stream(
        url, {}, "{}", [](std::string_view) {}, 5000, nullptr,
        [&](long code, const std::vector<std::pair<std::string, std::string>>&) {
          status = code;
        });
    check(!response.ok() && status == 429, "response_callback: 非 2xx 也回调");
  }
}

void test_request_json() {
  pi::provider::ChatRequest request;
  request.provider = "deepseek";
  request.model = "deepseek-flash";
  request.system = "sys";
  request.messages.push_back(pi::Json{{"role", "user"}, {"content", "hi"}});
  request.tools.push_back(pi::ToolSpec{"probe", "desc", pi::Json{{"type", "object"}}});
  request.thinking = true;
  request.effort = "max";
  request.max_tokens = 2048;
  request.temperature = 0.5;
  request.cache_retention = pi::provider::CacheRetention::Long;

  const pi::Json payload = pi::provider::chat_request_to_json(request);
  check(payload.value("provider", "") == "deepseek", "request_json: provider");
  check(payload.value("model", "") == "deepseek-flash", "request_json: model");
  check(payload.value("system", "") == "sys", "request_json: system");
  check(payload["messages"].size() == 1, "request_json: messages");
  check(payload["tools"].size() == 1 &&
            payload["tools"][0].value("name", "") == "probe",
        "request_json: tools");
  check(payload.value("maxTokens", 0) == 2048, "request_json: maxTokens");
  check(payload.value("cacheRetention", "") == "long", "request_json: cache");

  pi::provider::ChatRequest roundtrip;
  pi::provider::apply_chat_request_json(payload, roundtrip);
  check(roundtrip.system == "sys" && roundtrip.messages.size() == 1 &&
            roundtrip.tools.size() == 1,
        "request_json: 往返文本");
  check(roundtrip.thinking && roundtrip.effort == "max", "request_json: 往返 thinking");
  check(roundtrip.max_tokens == 2048, "request_json: 往返 maxTokens");
  check(roundtrip.temperature.has_value() && *roundtrip.temperature == 0.5,
        "request_json: 往返 temperature");
  check(roundtrip.cache_retention == pi::provider::CacheRetention::Long,
        "request_json: 往返 cache");

  pi::Json patch{{"system", "patched"},
                 {"thinking", false},
                 {"temperature", nullptr},
                 {"maxTokens", "bad"}};
  pi::provider::apply_chat_request_json(patch, roundtrip);
  check(roundtrip.system == "patched" && !roundtrip.thinking, "request_json: 局部修改");
  check(!roundtrip.temperature.has_value(), "request_json: 清除 temperature");
  check(roundtrip.max_tokens == 2048, "request_json: 非法字段保持原值");
}

void test_provider_urls() {
  check(pi::provider::anthropic_messages_url("https://api.anthropic.com") ==
            "https://api.anthropic.com/v1/messages",
        "url: anthropic 根路径");
  check(pi::provider::anthropic_messages_url("https://openrouter.ai/api/") ==
            "https://openrouter.ai/api/v1/messages",
        "url: anthropic 兼容端点");
  check(pi::provider::anthropic_messages_url("https://api.minimax.io/anthropic") ==
            "https://api.minimax.io/anthropic/v1/messages",
        "url: minimax anthropic");
  check(pi::provider::google_stream_url("https://generativelanguage.googleapis.com/v1beta",
                                        "gemini-2.5-pro") ==
            "https://generativelanguage.googleapis.com/v1beta/models/"
            "gemini-2.5-pro:streamGenerateContent?alt=sse",
        "url: google 归一化 v1beta");
  check(pi::provider::google_stream_url("", "gemini-2.5-pro") ==
            "https://generativelanguage.googleapis.com/v1beta/models/"
            "gemini-2.5-pro:streamGenerateContent?alt=sse",
        "url: google 默认 base");
}

bool has_header(const std::vector<std::string>& headers, const std::string& expected) {
  for (const auto& header : headers) {
    if (header == expected) {
      return true;
    }
  }
  return false;
}

void test_session_affinity_headers() {
  using pi::provider::append_session_affinity_headers;
  using pi::provider::SessionAffinityStyle;

  std::vector<std::string> chat;
  append_session_affinity_headers(chat, "sid", true, "openai",
                                  SessionAffinityStyle::OpenAiChat);
  check(has_header(chat, "session_id: sid") &&
            has_header(chat, "x-client-request-id: sid") &&
            has_header(chat, "x-session-affinity: sid"),
        "affinity: openai chat");

  std::vector<std::string> nosession;
  append_session_affinity_headers(nosession, "sid", true, "openai-nosession",
                                  SessionAffinityStyle::OpenAiChat);
  check(!has_header(nosession, "session_id: sid") &&
            has_header(nosession, "x-client-request-id: sid") &&
            has_header(nosession, "x-session-affinity: sid"),
        "affinity: openai-nosession chat");

  std::vector<std::string> chat_or;
  append_session_affinity_headers(chat_or, "sid", true, "openrouter",
                                  SessionAffinityStyle::OpenAiChat);
  check(has_header(chat_or, "x-session-id: sid") && !has_header(chat_or, "x-session-affinity: sid"),
        "affinity: openrouter chat");

  std::vector<std::string> disabled;
  append_session_affinity_headers(disabled, "sid", false, "openai",
                                  SessionAffinityStyle::OpenAiChat);
  check(disabled.empty(), "affinity: 未开启不发送");

  std::vector<std::string> empty_id;
  append_session_affinity_headers(empty_id, "", true, "openai",
                                  SessionAffinityStyle::OpenAiChat);
  check(empty_id.empty(), "affinity: 空 sessionId 不发送");

  std::vector<std::string> responses;
  append_session_affinity_headers(responses, "sid", true, "openai",
                                  SessionAffinityStyle::OpenAiResponses);
  check(has_header(responses, "session-id: sid") &&
            has_header(responses, "x-client-request-id: sid") &&
            !has_header(responses, "x-session-affinity: sid"),
        "affinity: openai responses");
  responses.clear();
  append_session_affinity_headers(responses, "sid", true, "openrouter",
                                  SessionAffinityStyle::OpenAiResponses);
  check(has_header(responses, "x-session-id: sid") &&
            !has_header(responses, "x-client-request-id: sid"),
        "affinity: openrouter responses");

  std::vector<std::string> anthropic;
  append_session_affinity_headers(anthropic, "sid", true, "openai",
                                  SessionAffinityStyle::Anthropic);
  check(has_header(anthropic, "x-session-affinity: sid") &&
            !has_header(anthropic, "session_id: sid"),
        "affinity: anthropic");
  anthropic.clear();
  append_session_affinity_headers(anthropic, "sid", true, "openrouter",
                                  SessionAffinityStyle::Anthropic);
  check(has_header(anthropic, "x-session-id: sid"), "affinity: openrouter anthropic");
}

void test_prompt_cache_fields() {
  Config config;
  config.model = "m";
  config.session_id = "sess-123";
  config.prompt_cache_key_mode = "enabled";
  config.supports_long_cache_retention = true;
  ChatRequest request;
  request.messages.push_back(user_text("hi"));
  request.cache_retention = pi::provider::CacheRetention::Short;

  Json body = pi::provider::build_openai_body(config, request);
  check(body.value("prompt_cache_key", "") == "sess-123", "prompt cache: short key");
  check(!body.contains("prompt_cache_retention"), "prompt cache: short 不发 retention");

  request.cache_retention = pi::provider::CacheRetention::Long;
  body = pi::provider::build_openai_body(config, request);
  check(body.value("prompt_cache_retention", "") == "24h", "prompt cache: long retention");

  config.prompt_cache_key_mode = "disabled";
  request.cache_retention = pi::provider::CacheRetention::Short;
  body = pi::provider::build_openai_body(config, request);
  check(!body.contains("prompt_cache_key"), "prompt cache: disabled 不发 key");

  config.prompt_cache_key_mode = "auto";
  config.base_url = "https://proxy.example.com/v1";
  body = pi::provider::build_openai_body(config, request);
  check(!body.contains("prompt_cache_key"), "prompt cache: auto 非 OpenAI 不发 key");
  config.base_url = "https://api.openai.com/v1";
  body = pi::provider::build_openai_body(config, request);
  check(body.contains("prompt_cache_key"), "prompt cache: auto OpenAI 发 key");

  config.supports_long_cache_retention = false;
  request.cache_retention = pi::provider::CacheRetention::Long;
  body = pi::provider::build_openai_body(config, request);
  check(!body.contains("prompt_cache_retention"), "prompt cache: 不支持长缓存");

  request.cache_retention = pi::provider::CacheRetention::Short;
  body = pi::provider::build_responses_body(config, request);
  check(body.value("prompt_cache_key", "") == "sess-123", "prompt cache: responses key");

  const std::string long_key(70, 'a');
  check(pi::provider::clamp_prompt_cache_key(long_key).size() == 64,
        "prompt cache: 64 字节 key");
  std::string cjk_key;
  for (int i = 0; i < 70; ++i) {
    cjk_key += "中";
  }
  check(pi::provider::clamp_prompt_cache_key(cjk_key).size() == 64 * 3,
        "prompt cache: UTF-8 边界截断");
}

void test_session_affinity_http() {
  Config config;
  config.api_key = "k";
  config.timeout_ms = 5000;
  config.max_retries = 0;
  config.model = "test-model";
  config.provider = "test";
  config.session_id = "sess-1";
  config.send_session_affinity_headers = true;
  config.session_affinity_format = "openai";

  LocalHttpServer server({HttpReply{200, kOpenAiStream, ""}});
  config.base_url = "http://127.0.0.1:" + std::to_string(server.port());
  auto provider = pi::provider::make_openai_provider(config);
  ChatRequest request;
  request.messages.push_back(user_text("hi"));
  const auto result = provider->chat(request);
  const std::string raw = server.last_request();
  check(result.text == "你好", "affinity http: 文本");
  check(raw.find("session_id: sess-1") != std::string::npos &&
            raw.find("x-client-request-id: sess-1") != std::string::npos &&
            raw.find("x-session-affinity: sess-1") != std::string::npos,
        "affinity http: 请求头");
}

void test_stop_reason_mapping() {
  using pi::provider::Api;
  check(pi::provider::map_stop_reason(Api::OpenAiCompletions, "max_tokens") == "length",
        "stop reason: openai max_tokens -> length");
  check(pi::provider::map_stop_reason(Api::OpenAiCompletions, "end_turn") == "stop",
        "stop reason: openai end_turn -> stop");
  check(pi::provider::map_stop_reason(Api::OpenAiCompletions, "length") == "length",
        "stop reason: openai length");
  check(pi::provider::map_stop_reason(Api::AnthropicMessages, "max_tokens") == "length",
        "stop reason: anthropic max_tokens -> length");
}

void test_stream_error_events() {
  {
    pi::provider::ResponsesStreamParser parser;
    parser.feed(R"(event: response.failed
data: {"type":"response.failed","response":{"error":{"message":"boom"}}})" "\n\n");
    bool threw = false;
    try {
      parser.finish();
    } catch (const std::exception&) {
      threw = true;
    }
    check(!threw, "responses: failed 后 finish 不误报中断");
    check(parser.error() == "boom", "responses: 保留 failed 错误信息");
  }
  {
    pi::provider::GoogleStreamParser parser;
    parser.feed(R"(data: {"promptFeedback":{"blockReason":"SAFETY"}})" "\n\n");
    bool threw = false;
    try {
      parser.finish();
    } catch (const std::exception&) {
      threw = true;
    }
    check(!threw, "gemini: blockReason 后 finish 不误报中断");
    check(parser.error().find("SAFETY") != std::string::npos, "gemini: 保留 blockReason");
  }
}

int main() {
  test_openai_parser();
  test_openai_reasoning_variants();
  test_cost_helpers();
  test_google_parser();
  test_responses_parser();
  test_google_body();
  test_responses_body();
  test_openai_parser_chunked();
  test_anthropic_parser();
  test_truncated_streams();
  test_openai_request();
  test_anthropic_request();
  test_anthropic_threads();
  test_anthropic_thread_fallback();
  test_session_message();
  test_empty_assistant_replay();
  test_tool_result_images();
  test_new_providers_http();
  test_relay_provider();
  test_request_json();
  test_response_callback();
  test_provider_error_classification();
  test_stream_event_json();
  test_stream_batcher();
  test_openai_response_callback();
  test_azure_http();
  test_bedrock_http();
  test_retry_helpers();
  test_provider_retry();
  test_provider_urls();
  test_session_affinity_headers();
  test_session_affinity_http();
  test_prompt_cache_fields();
  test_stop_reason_mapping();
  test_stream_error_events();
  test_stream_idle_timeout();
  test_abort_keeps_partial();
  test_live();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("provider: all checks passed");
  return 0;
}
