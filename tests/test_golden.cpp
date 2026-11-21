// JSON / RPC 事件与响应 golden 对拍。
//
// golden 由 pith 自身生成并纳入版本控制；用于锁定 JSON 事件流与 RPC
// 响应字段。与 pi 的形状对照见 docs/31-JSON与RPC对拍.md。
//
// 更新方式：PITH_UPDATE_GOLDEN=1 ./tests/test_golden

#include "agent/event_json.hpp"
#include "agent/loop.hpp"
#include "provider/types.hpp"
#include "rpc/server.hpp"
#include "session/store.hpp"
#include "tool_api/tool.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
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

using pi::agent::AgentEvent;
using pi::agent::AgentLoop;
using pi::agent::AgentOptions;
using pi::agent::Json;
using pi::agent::Tool;
using pi::agent::ToolContext;
using pi::agent::ToolRegistry;
using pi::agent::ToolResult;

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pith-golden-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

class ScriptedProvider final : public pi::provider::Provider {
public:
  using Handler = std::function<pi::provider::ChatResult(const pi::provider::ChatRequest&)>;

  Handler handler;

  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }

  pi::provider::ChatResult chat(const pi::provider::ChatRequest& request,
                                const pi::provider::EventCallback& on_event,
                                const std::atomic_bool*) override {
    pi::provider::ChatResult result = handler(request);
    if (on_event && !result.text.empty()) {
      pi::provider::StreamEvent event;
      event.kind = pi::provider::StreamEvent::Kind::TextDelta;
      event.text = result.text;
      on_event(event);
    }
    if (on_event) {
      pi::provider::StreamEvent event;
      event.kind = pi::provider::StreamEvent::Kind::Stop;
      event.stop_reason = result.stop_reason;
      on_event(event);
    }
    return result;
  }
};

class EchoTool final : public Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "golden_tool"; }
  [[nodiscard]] std::string_view description() const noexcept override { return "测试工具"; }
  [[nodiscard]] Json parameters() const override {
    return Json::parse(
        R"({"type":"object","properties":{"text":{"type":"string"}},"required":["text"]})");
  }
  ToolResult execute(const Json& arguments, const ToolContext&) override {
    return ToolResult{"echo: " + arguments.value("text", ""), false, Json::object()};
  }
};

pi::provider::ChatResult text_reply(std::string text) {
  pi::provider::ChatResult result;
  result.text = std::move(text);
  result.stop_reason = "stop";
  result.provider = "golden";
  result.model = "golden-model";
  result.api = "openai-completions";
  result.response_id = "resp-golden";
  result.usage.input_tokens = 11;
  result.usage.output_tokens = 4;
  result.usage.total_tokens = 15;
  return result;
}

pi::provider::ChatResult tool_reply() {
  pi::provider::ChatResult result;
  pi::provider::ToolCall call;
  call.index = 0;
  call.id = "call-golden";
  call.name = "golden_tool";
  call.arguments = R"({"text":"hi"})";
  result.tool_calls.push_back(std::move(call));
  result.stop_reason = "toolUse";
  result.provider = "golden";
  result.model = "golden-model";
  result.api = "openai-completions";
  result.response_id = "resp-golden";
  return result;
}

// 去掉时间、路径等每次运行都会变化的字段，保证 golden 稳定。
Json normalize(Json value) {
  if (value.is_object()) {
    for (auto& [key, item] : value.items()) {
      if (key == "timestamp" || key == "durationMs") {
        item = 0;
      } else if (key == "sessionId") {
        item = "<session-id>";
      } else if (key == "sessionFile") {
        item = "<session-file>";
      } else if (key == "cwd") {
        item = "<cwd>";
      } else if (key == "leafId") {
        item = "<leaf-id>";
      } else {
        item = normalize(std::move(item));
      }
    }
  } else if (value.is_array()) {
    for (auto& item : value) {
      item = normalize(std::move(item));
    }
  }
  return value;
}

std::string normalize_line(const Json& value) {
  return normalize(value).dump();
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

void write_file(const std::filesystem::path& path, const std::string& text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path);
  out << text;
}

void compare_golden(const std::filesystem::path& path, const std::string& actual,
                    const char* what) {
  if (std::getenv("PITH_UPDATE_GOLDEN") != nullptr) {
    write_file(path, actual);
    std::fprintf(stderr, "updated golden: %s\n", path.c_str());
    return;
  }
  const std::string expected = read_file(path);
  if (expected == actual) {
    return;
  }
  std::fprintf(stderr, "FAIL: %s golden 不匹配: %s\n", what, path.c_str());
  std::istringstream expected_lines(expected);
  std::istringstream actual_lines(actual);
  std::string a;
  std::string b;
  int line = 1;
  while (std::getline(expected_lines, a) || std::getline(actual_lines, b)) {
    if (a != b) {
      std::fprintf(stderr, "  第 %d 行\n  - %s\n  + %s\n", line, a.c_str(), b.c_str());
      break;
    }
    ++line;
    a.clear();
    b.clear();
  }
  std::fprintf(stderr, "  设置 PITH_UPDATE_GOLDEN=1 可重新生成。\n");
  ++g_failures;
}

std::string run_agent_golden(const std::string& prompt, ScriptedProvider& provider,
                             ToolRegistry& tools, const std::filesystem::path& dir,
                             const std::filesystem::path& session_path) {
  auto session = pi::session::Session::create(session_path, "/tmp/golden", "golden-session");
  session.append_message(Json{{"role", "system"}, {"content", "system prompt"}});

  AgentOptions options;
  options.cwd = dir;
  options.provider = "golden";
  options.model = "golden-model";
  options.thinking = false;
  AgentLoop loop(provider, session, tools, options);

  std::ostringstream out;
  out << normalize_line(pi::agent::session_event_to_json(session.header().version,
                                                         session.header().id,
                                                         "2026-01-01T00:00:00.000Z", "/tmp/golden"))
      << '\n';
  const auto result = loop.run(prompt, [&](const AgentEvent& event) {
    out << normalize_line(pi::agent::agent_event_to_json(event)) << '\n';
  });
  out << normalize_line(pi::agent::agent_settled_event_to_json(result.aborted, result.error))
      << '\n';
  return out.str();
}

void test_json_text_golden() {
  TempDir dir;
  ScriptedProvider provider;
  provider.handler = [](const pi::provider::ChatRequest&) { return text_reply("你好"); };
  ToolRegistry tools;

  const std::string actual =
      run_agent_golden("hello", provider, tools, dir.path, dir.path / "text.jsonl");
  compare_golden(std::filesystem::path{PITH_GOLDEN_DIR} / "json_text.jsonl", actual, "json text");
}

void test_json_tool_golden() {
  TempDir dir;
  ScriptedProvider provider;
  int calls = 0;
  provider.handler = [&](const pi::provider::ChatRequest&) {
    if (calls++ == 0) {
      return tool_reply();
    }
    return text_reply("完成");
  };
  ToolRegistry tools;
  tools.add(std::make_shared<EchoTool>());

  const std::string actual =
      run_agent_golden("调用工具", provider, tools, dir.path, dir.path / "tool.jsonl");
  compare_golden(std::filesystem::path{PITH_GOLDEN_DIR} / "json_tool.jsonl", actual, "json tool");
}

void test_rpc_get_state_golden() {
  TempDir dir;
  auto session =
      pi::session::Session::create(dir.path / "rpc.jsonl", "/tmp/golden", "golden-session");
  ScriptedProvider provider;
  provider.handler = [](const pi::provider::ChatRequest&) { return text_reply("unused"); };
  ToolRegistry tools;
  AgentOptions options;
  options.cwd = dir.path;
  options.thinking = false;
  AgentLoop loop(provider, session, tools, options);

  pi::rpc::Meta meta;
  meta.cwd = "/tmp/golden";
  meta.session_file = "/tmp/golden/session.jsonl";
  meta.session_id = "golden-session";
  meta.provider = "golden";
  meta.model = "golden-model";
  meta.model_name = "Golden Model";
  meta.base_url = "http://127.0.0.1/v1";
  meta.api = "openai-completions";
  meta.thinking_level = "off";
  meta.context_window = 100000;
  meta.max_tokens = 4096;

  std::istringstream input(R"({"id":"1","type":"get_state"})"
                           "\n");
  std::ostringstream output;
  pi::rpc::Server server(loop, session, pi::context::Resources{}, pi::rpc::ModelControl{},
                         pi::rpc::BashControl{}, pi::rpc::SessionControl{},
                         pi::rpc::PluginControl{}, std::move(meta), input, output);
  check(server.serve() == 0, "rpc golden: serve");

  std::istringstream records(output.str());
  std::string line;
  std::ostringstream normalized;
  while (std::getline(records, line)) {
    if (line.empty()) {
      continue;
    }
    normalized << normalize_line(Json::parse(line)) << '\n';
  }
  compare_golden(std::filesystem::path{PITH_GOLDEN_DIR} / "rpc_get_state.jsonl", normalized.str(),
                 "rpc get_state");
}

} // namespace

int main() {
  test_json_text_golden();
  test_json_tool_golden();
  test_rpc_get_state_golden();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("golden: all checks passed");
  return 0;
}
