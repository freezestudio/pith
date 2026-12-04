#include "provider/bedrock.hpp"
#include "base/aws_sign.hpp"
#include "base/crypto.hpp"

#include <cstdint>
#include <cstdio>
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

using pi::provider::Json;

void test_crypto() {
  check(pi::crypto::sha256_hex("abc") ==
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "crypto: sha256 abc");
  check(pi::crypto::sha256_hex("") ==
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
        "crypto: sha256 empty");
  check(pi::crypto::hex(
            pi::crypto::hmac_sha256("key", "The quick brown fox jumps over the lazy dog")) ==
            "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8",
        "crypto: hmac");
}

void test_sigv4() {
  pi::aws::Credentials credentials{"AKIDEXAMPLE", "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY", ""};
  const auto headers = pi::aws::sign_v4(
      "GET", "https://iam.amazonaws.com/?Action=ListUsers&Version=2010-05-08", "", "us-east-1",
      "iam", credentials, {"Content-Type: application/x-www-form-urlencoded; charset=utf-8"},
      "20150830T123600Z");
  bool found = false;
  for (const auto& header : headers) {
    if (header.starts_with("Authorization: ")) {
      found = header.find(
                  "Signature=5d672d79c15b13162d9279b0855cfba6789a8edb4c82c400e06b5924a6f2b5d7") !=
              std::string::npos;
    }
  }
  check(found, "aws: sigv4 官方测试向量");
}

void test_bedrock_body() {
  pi::provider::ChatRequest request;
  request.system = "SYS";
  request.messages.push_back(
      Json{{"role", "user"}, {"content", Json::array({Json{{"type", "text"}, {"text", "hi"}}})}});
  Json assistant = Json::object();
  assistant["role"] = "assistant";
  assistant["content"] = Json::array(
      {Json{{"type", "text"}, {"text", "ok"}}, Json{{"type", "toolCall"},
                                                    {"id", "call_1"},
                                                    {"name", "get_weather"},
                                                    {"arguments", Json{{"city", "北京"}}}}});
  request.messages.push_back(assistant);
  request.messages.push_back(
      Json{{"role", "toolResult"},
           {"toolCallId", "call_1"},
           {"toolName", "get_weather"},
           {"isError", false},
           {"content", Json::array({Json{{"type", "text"}, {"text", "晴"}}})}});
  pi::provider::ToolSpec tool;
  tool.name = "get_weather";
  tool.description = "weather";
  tool.parameters = Json::parse(R"({"type":"object","properties":{}})");
  request.tools.push_back(tool);

  pi::provider::Config config;
  const Json body = pi::provider::build_bedrock_body(config, request);
  check(body["system"][0]["text"] == "SYS", "bedrock body: system");
  check(body["messages"].size() == 3, "bedrock body: messages");
  check(body["messages"][1]["content"][1].contains("toolUse"), "bedrock body: toolUse");
  check(body["messages"][2]["content"][0]["toolResult"]["toolUseId"] == "call_1",
        "bedrock body: toolResult");
  check(body["toolConfig"]["tools"][0]["toolSpec"]["name"] == "get_weather", "bedrock body: tools");

  config.bedrock_reasoning_effort = true;
  request.reasoning_model = true;
  request.thinking = true;
  request.effort = "high";
  const Json reasoning = pi::provider::build_bedrock_body(config, request);
  check(reasoning["additionalModelRequestFields"].value("reasoning_effort", "") == "high",
        "bedrock body: reasoning_effort");
  request.thinking = false;
  const Json reasoning_off = pi::provider::build_bedrock_body(config, request);
  check(reasoning_off["additionalModelRequestFields"].value("reasoning_effort", "") == "none",
        "bedrock body: thinking off 发送 none");
  config.bedrock_reasoning_effort = false;
  const Json no_reasoning = pi::provider::build_bedrock_body(config, request);
  check(!no_reasoning.contains("additionalModelRequestFields"),
        "bedrock body: 非 Kimi/GLM 不发 reasoning_effort");
}

std::string be32(std::uint32_t value) {
  std::string out(4, '\0');
  out[0] = static_cast<char>((value >> 24) & 0xFF);
  out[1] = static_cast<char>((value >> 16) & 0xFF);
  out[2] = static_cast<char>((value >> 8) & 0xFF);
  out[3] = static_cast<char>(value & 0xFF);
  return out;
}

std::string event_frame(const std::string& event_type, const std::string& payload) {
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
  frame += be32(0); // prelude crc（解析器不校验）
  frame += headers;
  frame += payload;
  frame += be32(0); // message crc
  return frame;
}

void test_bedrock_parser() {
  pi::provider::BedrockEventStreamParser parser;
  std::string stream;
  stream += event_frame("messageStart", R"({"role":"assistant"})");
  stream += event_frame("contentBlockDelta", R"({"contentBlockIndex":0,"delta":{"text":"hello"}})");
  stream += event_frame("messageStop", R"({"stopReason":"end_turn"})");
  stream +=
      event_frame("metadata", R"({"usage":{"inputTokens":5,"outputTokens":2,"totalTokens":7}})");

  parser.feed(stream.substr(0, 20));
  parser.feed(stream.substr(20));
  parser.finish();

  const auto& result = parser.result();
  check(result.text == "hello", "bedrock parser: 文本");
  check(result.stop_reason == "stop", "bedrock parser: stop");
  check(result.usage.total_tokens == 7, "bedrock parser: usage");
  check(parser.error().empty(), "bedrock parser: 无错误");
}

} // namespace

int main() {
  test_crypto();
  test_sigv4();
  test_bedrock_body();
  test_bedrock_parser();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("aws: all checks passed");
  return 0;
}
