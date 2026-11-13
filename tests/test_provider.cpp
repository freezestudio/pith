#include "provider/anthropic.hpp"
#include "provider/openai.hpp"
#include "provider/types.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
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
}

void test_anthropic_request() {
  Config config;
  config.model = "deepseek-flash";

  ChatRequest request;
  request.system = "你是助手";
  request.messages = {
      Json::parse(R"({"role":"system","content":[{"type":"text","text":"补充规则"}]})"),
      user_text("你好"),
  };

  const Json body = pi::provider::build_anthropic_body(config, request);
  check(body["system"] == "你是助手\n\n补充规则", "anthropic body: system 合并");
  check(body["messages"].size() == 1, "anthropic body: 跳过 system 消息");
  check(body["thinking"]["type"] == "enabled", "anthropic body: thinking");
  check(body["output_config"]["effort"] == "high", "anthropic body: effort");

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
  if (messages.size() == 2) {
    check(messages[0]["content"][0]["type"] == "thinking", "anthropic: thinking 块");
    check(messages[0]["content"][0]["signature"] == "sig-1", "anthropic: thinking 签名");
    check(messages[0]["content"][1]["type"] == "tool_use", "anthropic: tool_use 块");
    check(messages[1]["role"] == "user", "anthropic: tool_result 使用 user 角色");
    check(messages[1]["content"].size() == 2, "anthropic: 两个 tool_result");
    check(messages[1]["content"][1]["is_error"] == true, "anthropic: is_error");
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
  check(message["stopReason"] == "toolUse", "session msg: stopReason");
  check(message["timestamp"] == 123456, "session msg: timestamp");

  // 参数不是合法 JSON 时保留原文，工具层可据此报错。
  pi::provider::ToolCall broken;
  broken.arguments = "{not json";
  check(broken.parsed_arguments().contains("__raw"), "session msg: 坏参数保留原文");
}

void test_live() {
  const char* key = std::getenv("DEEPSEEK_API_KEY");
  const char* enabled = std::getenv("PI_CPP_LIVE_TESTS");
  if (key == nullptr || *key == '\0' || enabled == nullptr || std::string_view{enabled} != "1") {
    std::printf("SKIP: 未设置 DEEPSEEK_API_KEY 或 PI_CPP_LIVE_TESTS=1，跳过真实 API 测试\n");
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

  // 3) Anthropic 兼容：thinking + 工具调用
  {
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

    auto provider = pi::provider::make_anthropic_provider(config);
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
  }
}

} // namespace

int main() {
  test_openai_parser();
  test_openai_parser_chunked();
  test_anthropic_parser();
  test_openai_request();
  test_anthropic_request();
  test_session_message();
  test_live();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("provider: all checks passed");
  return 0;
}
