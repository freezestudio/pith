#include "agent/event_json.hpp"
#include "agent/loop.hpp"
#include "tool_api/tool.hpp"
#include "provider/types.hpp"
#include "session/store.hpp"
#include "tool/tool_search.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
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
using pi::agent::Tool;
using pi::agent::ToolContext;
using pi::agent::ToolExecutionMode;
using pi::agent::ToolRegistry;
using pi::agent::ToolResult;
using pi::provider::ChatRequest;
using pi::provider::ChatResult;
using pi::provider::Json;
using pi::provider::StreamEvent;
using pi::provider::ToolCall;

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-agent-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

class MockProvider final : public pi::provider::Provider {
public:
  using Handler = std::function<ChatResult(const ChatRequest&, const std::atomic_bool*)>;

  Handler handler;

  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }

  ChatResult chat(const ChatRequest& request, const pi::provider::EventCallback& on_event,
                  const std::atomic_bool* cancel) override {
    requests.push_back(request);
    ChatResult result = handler(request, cancel);
    if (on_event && !result.text.empty()) {
      StreamEvent event;
      event.kind = StreamEvent::Kind::TextDelta;
      event.text = result.text;
      on_event(event);
    }
    if (on_event) {
      StreamEvent event;
      event.kind = StreamEvent::Kind::Stop;
      event.stop_reason = result.stop_reason;
      on_event(event);
    }
    return result;
  }

  std::vector<ChatRequest> requests;
};

class MockTool final : public Tool {
public:
  explicit MockTool(std::string tool_name) : name_(std::move(tool_name)) {}

  [[nodiscard]] std::string_view name() const noexcept override { return name_; }
  [[nodiscard]] std::string_view description() const noexcept override { return "测试工具"; }
  [[nodiscard]] Json parameters() const override {
    return Json::parse(
        R"({"type":"object","properties":{"text":{"type":"string"}},"required":["text"]})");
  }

  [[nodiscard]] pi::agent::ToolExecutionMode execution_mode() const noexcept override {
    return mode;
  }

  ToolResult execute_with_updates(const Json& arguments, const ToolContext& context,
                                  const pi::agent::ToolUpdateCallback& on_update) override {
    if (on_update && stream_updates) {
      on_update("part1\n");
      on_update("part2\n");
    }
    return execute(arguments, context);
  }

  ToolResult execute(const Json& arguments, const ToolContext&) override {
    ++calls;
    last_arguments = arguments;
    if (hook) {
      hook();
    }
    return ToolResult{"echo: " + arguments.value("text", ""), false, Json::object()};
  }

  std::function<void()> hook;
  int calls = 0;
  bool stream_updates = false;
  Json last_arguments = Json::object();
  pi::agent::ToolExecutionMode mode = pi::agent::ToolExecutionMode::Sequential;

private:
  std::string name_;
};

ChatResult text_reply(std::string text) {
  ChatResult result;
  result.text = std::move(text);
  result.stop_reason = "stop";
  result.model = "mock-model";
  result.provider = "mock";
  result.api = "openai-completions";
  result.usage.input_tokens = 10;
  result.usage.output_tokens = 5;
  result.usage.total_tokens = 15;
  return result;
}

ChatResult tool_reply(std::vector<ToolCall> calls) {
  ChatResult result;
  result.tool_calls = std::move(calls);
  result.stop_reason = "toolUse";
  result.model = "mock-model";
  result.provider = "mock";
  result.api = "openai-completions";
  return result;
}

ToolCall make_call(int index, std::string id, std::string name, std::string arguments) {
  ToolCall call;
  call.index = index;
  call.id = std::move(id);
  call.name = std::move(name);
  call.arguments = std::move(arguments);
  return call;
}

std::size_t count_events(const std::vector<AgentEvent>& events, AgentEvent::Kind kind) {
  std::size_t n = 0;
  for (const auto& event : events) {
    if (event.kind == kind) {
      ++n;
    }
  }
  return n;
}

void test_single_turn() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "single.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) { return text_reply("你好"); };

  AgentOptions options;
  options.system = "系统提示";
  options.provider = "deepseek";
  options.model = "deepseek-flash";
  struct SeenStream {
    std::string provider;
    std::string model;
    std::string api;
    pi::provider::StreamEvent::Kind kind;
    std::string text;
    std::string stop_reason;
  };
  std::vector<SeenStream> stream_events;
  options.on_provider_stream_event =
      [&](const pi::provider::ProviderStreamInfo& info,
          const pi::provider::StreamEvent& event) {
        stream_events.push_back(SeenStream{info.provider, info.model, info.api, event.kind,
                                           event.text, event.stop_reason});
      };
  AgentLoop loop(provider, session, tools, options);

  std::vector<AgentEvent> events;
  const auto result =
      loop.run("打个招呼", [&](const AgentEvent& event) { events.push_back(event); });

  check(result.completed && !result.aborted, "single: 正常完成");
  check(result.turns == 1, "single: 一轮");
  check(session.size() == 2, "single: 会话两条");
  const auto branch = session.active_branch();
  check(branch.size() == 2, "single: 分支长度");
  if (branch.size() == 2) {
    check(branch[0]->message().role() == "user", "single: 第一条是 user");
    check(branch[1]->message().role() == "assistant", "single: 第二条是 assistant");
    check(branch[1]->message().text() == "你好", "single: assistant 文本");
  }

  check(provider.requests.size() == 1, "single: 一次请求");
  check(provider.requests[0].system == "系统提示", "single: system 透传");
  check(provider.requests[0].messages.size() == 1, "single: 请求包含一条 user");

  check(count_events(events, AgentEvent::Kind::AgentStart) == 1, "single: AgentStart");
  check(count_events(events, AgentEvent::Kind::TurnStart) == 1, "single: TurnStart");
  check(count_events(events, AgentEvent::Kind::MessageStart) == 2, "single: MessageStart");
  check(!events.empty() && events.front().kind == AgentEvent::Kind::AgentStart,
        "single: AgentStart 最先");
  if (events.size() > 2) {
    check(events[1].kind == AgentEvent::Kind::MessageStart &&
              events[1].message.value("role", "") == "user",
          "single: 用户消息先 start");
  }
  check(count_events(events, AgentEvent::Kind::MessageDelta) == 3,
        "single: MessageDelta（start/delta/end）");
  check(count_events(events, AgentEvent::Kind::MessageEnd) == 2,
        "single: user+assistant MessageEnd");
  check(count_events(events, AgentEvent::Kind::AgentEnd) == 1, "single: AgentEnd");

  check(stream_events.size() == 2, "single: provider_stream_event 数量");
  if (stream_events.size() == 2) {
    check(stream_events[0].provider == "deepseek" && stream_events[0].model == "deepseek-flash" &&
              stream_events[0].api == "openai-completions",
          "single: provider_stream_event 元数据");
    check(stream_events[0].kind == pi::provider::StreamEvent::Kind::TextDelta &&
              stream_events[0].text == "你好",
          "single: provider_stream_event 文本");
    check(stream_events[1].kind == pi::provider::StreamEvent::Kind::Stop,
          "single: provider_stream_event 结束");
  }

  auto reloaded = pi::session::Session::load(dir.path / "single.jsonl");
  check(reloaded.size() == 2, "single: 持久化");
}

void test_before_provider_request() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "hook.jsonl", "/tmp");
  ToolRegistry tools;
  tools.add(std::make_shared<MockTool>("probe"));
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) { return text_reply("ok"); };

  AgentOptions options;
  options.system = "原始提示";
  options.provider = "deepseek";
  options.model = "deepseek-flash";
  std::string seen_provider;
  std::string seen_model;
  options.before_provider_request = [&](pi::provider::ChatRequest& request) {
    seen_provider = request.provider;
    seen_model = request.model;
    request.system += " [plugin]";
    request.max_tokens = 1234;
    request.tools.clear();
  };
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("hi", {});
  check(result.completed, "before_provider_request: 完成");
  check(seen_provider == "deepseek" && seen_model == "deepseek-flash",
        "before_provider_request: 元数据");
  check(provider.requests.size() == 1, "before_provider_request: 一次请求");
  check(provider.requests[0].system == "原始提示 [plugin]",
        "before_provider_request: 修改 system");
  check(provider.requests[0].max_tokens == 1234, "before_provider_request: 修改 maxTokens");
  check(provider.requests[0].tools.empty(), "before_provider_request: 修改 tools");
}

void test_context_hook() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "context.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) { return text_reply("ok"); };

  AgentOptions options;
  bool called = false;
  options.context_hook = [&](std::vector<Json>& messages) {
    called = true;
    messages.clear();
  };
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("hi", {});
  check(result.completed, "context: 完成");
  check(called, "context: 钩子被调用");
  check(provider.requests.size() == 1 && provider.requests[0].messages.empty(),
        "context: 请求消息被改写");
}

void test_intercept_tool() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "intercept.jsonl", "/tmp");
  ToolRegistry tools;
  auto echo = std::make_shared<MockTool>("echo");
  MockTool* echo_raw = echo.get();
  tools.add(echo);

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "echo", R"({"text":"original"})")});
    }
    return text_reply("done");
  };

  AgentOptions options;
  options.intercept_tool = [](const std::string&, Json& arguments) -> std::optional<std::string> {
    arguments["text"] = "rewritten";
    return std::nullopt;
  };
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("rewrite", {});
  check(result.completed, "intercept: 完成");
  check(echo_raw->last_arguments.value("text", "") == "rewritten", "intercept: 参数被改写");

  AgentOptions denied_options;
  denied_options.intercept_tool =
      [](const std::string&, Json&) -> std::optional<std::string> { return "denied"; };
  auto session2 = pi::session::Session::create(dir.path / "deny.jsonl", "/tmp");
  MockProvider denied_provider;
  int denied_requests = 0;
  denied_provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (denied_requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "echo", R"({"text":"original"})")});
    }
    return text_reply("done");
  };
  AgentLoop denied(denied_provider, session2, tools, denied_options);
  const auto denied_result = denied.run("deny", {});
  check(denied_result.completed, "intercept: 拒绝后仍完成");
  const auto branch = session2.active_branch();
  const pi::session::Entry* tool_entry = nullptr;
  for (const auto* entry : branch) {
    if (entry->is_message() && entry->message().role() == "toolResult") {
      tool_entry = entry;
    }
  }
  check(tool_entry != nullptr && tool_entry->message().is_error(),
        "intercept: 拒绝写入错误结果");
}

void test_event_observer() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "observe.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) { return text_reply("ok"); };

  AgentOptions options;
  std::vector<AgentEvent::Kind> observed;
  options.on_event = [&](const AgentEvent& event) { observed.push_back(event.kind); };
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("hello", {});
  check(result.completed, "observe: 完成");
  check(std::find(observed.begin(), observed.end(), AgentEvent::Kind::AgentStart) !=
            observed.end(),
        "observe: AgentStart");
  check(std::find(observed.begin(), observed.end(), AgentEvent::Kind::TurnStart) !=
            observed.end(),
        "observe: TurnStart");
  check(std::find(observed.begin(), observed.end(), AgentEvent::Kind::AgentEnd) != observed.end(),
        "observe: AgentEnd");
}

void test_tool_round_trip() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "tools.jsonl", "/tmp");
  ToolRegistry tools;
  auto echo = std::make_shared<MockTool>("echo");
  MockTool* echo_raw = echo.get();
  tools.add(echo);

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "echo", R"({"text":"hi"})")});
    }
    return text_reply("完成");
  };

  AgentLoop loop(provider, session, tools);

  std::vector<AgentEvent> events;
  const auto result = loop.run("用工具", [&](const AgentEvent& event) { events.push_back(event); });

  check(result.completed, "tools: 完成");
  check(result.turns == 2, "tools: 两轮");
  check(echo_raw->calls == 1, "tools: 工具执行一次");
  check(echo_raw->last_arguments.value("text", "") == "hi", "tools: 参数透传");
  check(session.size() == 4, "tools: user/assistant/toolResult/assistant");

  const auto branch = session.active_branch();
  check(branch[2]->message().role() == "toolResult", "tools: 第三条是 toolResult");
  check(branch[2]->message().text() == "echo: hi", "tools: 工具结果文本");
  check(!branch[2]->message().is_error(), "tools: 非错误");

  check(provider.requests.size() == 2, "tools: 两次请求");
  check(provider.requests[1].messages.size() == 3, "tools: 第二次请求带上工具结果");
  check(provider.requests[1].messages.size() >= 3 &&
            provider.requests[1].messages.back().value("role", "") == "toolResult",
        "tools: 最后一条是 toolResult");
  check(provider.requests[0].tools.size() == 1, "tools: 工具 schema 透传");

  check(count_events(events, AgentEvent::Kind::ToolStart) == 1, "tools: ToolStart");
  check(count_events(events, AgentEvent::Kind::ToolEnd) == 1, "tools: ToolEnd");

  auto reloaded = pi::session::Session::load(dir.path / "tools.jsonl");
  check(reloaded.size() == 4, "tools: 持久化");
}

void test_unknown_tool() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "unknown.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "nope", "{}")});
    }
    return text_reply("收到错误");
  };

  AgentLoop loop(provider, session, tools);
  const auto result = loop.run("调用不存在的工具");

  check(result.completed, "unknown: 完成");
  check(session.size() == 4, "unknown: 会话完整");
  const auto branch = session.active_branch();
  check(branch[2]->message().is_error(), "unknown: toolResult 标记错误");
  check(branch[2]->message().text().find("未知工具") != std::string::npos, "unknown: 错误文本");
}

void test_bad_arguments() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "bad.jsonl", "/tmp");
  ToolRegistry tools;
  auto echo = std::make_shared<MockTool>("echo");
  MockTool* echo_raw = echo.get();
  tools.add(echo);

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "echo", "{not json")});
    }
    return text_reply("参数错误");
  };

  AgentLoop loop(provider, session, tools);
  const auto result = loop.run("坏参数");

  check(result.completed, "bad args: 完成");
  check(echo_raw->calls == 0, "bad args: 不执行工具");
  check(session.active_branch()[2]->message().is_error(), "bad args: 标记错误");
}

void test_clear_queue() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "queue.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) { return text_reply("ok"); };
  AgentLoop loop(provider, session, tools, AgentOptions{});

  loop.steer("steer-1");
  loop.follow_up("follow-1");
  check(loop.queued_count() == 2, "queue: 两条排队");
  const auto cleared = loop.clear_queue();
  check(cleared.steering.size() == 1 && cleared.steering[0] == "steer-1", "queue: 返回 steering");
  check(cleared.follow_up.size() == 1 && cleared.follow_up[0] == "follow-1",
        "queue: 返回 followUp");
  check(loop.queued_count() == 0, "queue: 清空");
}

void test_steering_does_not_interrupt_tools() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "steer.jsonl", "/tmp");
  ToolRegistry tools;
  auto echo = std::make_shared<MockTool>("echo");
  MockTool* echo_raw = echo.get();
  tools.add(echo);

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({
          make_call(0, "call_1", "echo", R"({"text":"一"})"),
          make_call(1, "call_2", "echo", R"({"text":"二"})"),
      });
    }
    return text_reply("已转向");
  };

  AgentLoop loop(provider, session, tools);
  bool steered = false;
  echo_raw->hook = [&loop, &steered] {
    if (steered) {
      return;
    }
    steered = true;
    loop.steer("换个方向");
  };

  const auto result = loop.run("开始", {});

  check(result.completed, "steer: 完成");
  check(echo_raw->calls == 2, "steer: 当前工具批完整执行");
  check(session.size() == 6, "steer: user/assistant/2×toolResult/steer/assistant");

  const auto branch = session.active_branch();
  if (branch.size() == 6) {
    check(branch[2]->message().text() == "echo: 一", "steer: 第一个工具结果");
    check(!branch[3]->message().is_error(), "steer: 第二个工具不中断");
    check(branch[3]->message().text() == "echo: 二", "steer: 第二个工具结果");
    check(branch[4]->message().role() == "user", "steer: steering 消息");
    check(branch[4]->message().text() == "换个方向", "steer: steering 内容");
  }

  check(provider.requests.size() == 2, "steer: 两次请求");
  check(provider.requests[1].messages.size() == 5, "steer: 第二次请求含中途消息");
}

void test_image_input() {
  TempDir dir;
  const auto image = Json{{"type", "image"}, {"mimeType", "image/png"}, {"data", "aGVsbG8="}};

  {
    auto session = pi::session::Session::create(dir.path / "no-image.jsonl", "/tmp");
    ToolRegistry tools;
    MockProvider provider;
    provider.handler = [](const ChatRequest&, const std::atomic_bool*) { return text_reply("ok"); };
    AgentOptions options;
    options.supports_images = false;
    AgentLoop loop(provider, session, tools, options);
    const auto result = loop.run("看图", {}, {image});
    check(!result.error.empty() && result.error.find("不支持图片") != std::string::npos,
          "image: 非视觉模型拒绝");
    check(provider.requests.empty(), "image: 拒绝时未请求 provider");
    check(session.size() == 0, "image: 拒绝时未写入会话");
  }

  {
    auto session = pi::session::Session::create(dir.path / "image.jsonl", "/tmp");
    ToolRegistry tools;
    MockProvider provider;
    provider.handler = [](const ChatRequest&, const std::atomic_bool*) { return text_reply("ok"); };
    AgentOptions options;
    options.supports_images = true;
    AgentLoop loop(provider, session, tools, options);
    const auto result = loop.run("看图", {}, {image});
    check(result.completed, "image: 完成");
    check(provider.requests.size() == 1, "image: 一次请求");
    if (!provider.requests.empty()) {
      const auto& content = provider.requests[0].messages.front()["content"];
      check(content.size() == 2 && content[1].value("type", "") == "image",
            "image: 请求包含 image block");
    }
  }
}

void test_auto_retry() {
  TempDir dir;
  {
    auto session = pi::session::Session::create(dir.path / "retry.jsonl", "/tmp");
    ToolRegistry tools;
    MockProvider provider;
    int calls = 0;
    provider.handler = [&calls](const ChatRequest&, const std::atomic_bool*) {
      ++calls;
      if (calls < 3) {
        throw std::runtime_error("boom");
      }
      return text_reply("OK");
    };
    AgentOptions options;
    options.auto_retry = true;
    options.auto_retry_max = 3;
    options.auto_retry_base_ms = 1;
    AgentLoop loop(provider, session, tools, options);
    int starts = 0;
    int ends = 0;
    const auto result = loop.run("hi", [&](const AgentEvent& event) {
      if (event.kind == AgentEvent::Kind::AutoRetryStart) {
        ++starts;
      } else if (event.kind == AgentEvent::Kind::AutoRetryEnd) {
        ++ends;
      }
    });
    check(result.completed, "retry: 最终成功");
    check(calls == 3 && provider.requests.size() == 3, "retry: 请求三次");
    check(starts == 2 && ends == 2, "retry: 事件两次");
    check(session.message_count() == 2, "retry: 只落盘一条 assistant");
  }

  {
    auto session = pi::session::Session::create(dir.path / "no-retry.jsonl", "/tmp");
    ToolRegistry tools;
    MockProvider provider;
    provider.handler = [](const ChatRequest&, const std::atomic_bool*) -> ChatResult {
      throw pi::provider::ProviderError{pi::provider::ErrorKind::ServerError, "boom", 500};
    };
    AgentOptions options;
    options.auto_retry = false;
    AgentLoop loop(provider, session, tools, options);
    const auto result = loop.run("hi");
    check(!result.completed && result.error == "boom", "retry: 关闭时不重试");
    check(provider.requests.size() == 1, "retry: 关闭时一次请求");
  }

  {
    auto session = pi::session::Session::create(dir.path / "bad-request.jsonl", "/tmp");
    ToolRegistry tools;
    MockProvider provider;
    provider.handler = [](const ChatRequest&, const std::atomic_bool*) -> ChatResult {
      throw pi::provider::ProviderError{pi::provider::ErrorKind::BadRequest, "bad request"};
    };
    AgentOptions options;
    options.auto_retry = true;
    options.auto_retry_base_ms = 1;
    AgentLoop loop(provider, session, tools, options);
    const auto result = loop.run("hi");
    check(!result.completed && result.error.find("bad request") != std::string::npos,
          "retry: 400 直接失败");
    check(provider.requests.size() == 1, "retry: 400 不重试");
  }

  {
    auto session = pi::session::Session::create(dir.path / "abort-retry.jsonl", "/tmp");
    ToolRegistry tools;
    MockProvider provider;
    provider.handler = [](const ChatRequest&, const std::atomic_bool*) -> ChatResult {
      throw std::runtime_error("boom");
    };
    AgentOptions options;
    options.auto_retry = true;
    options.auto_retry_max = 5;
    options.auto_retry_base_ms = 200;
    AgentLoop loop(provider, session, tools, options);
    const auto result = loop.run("hi", [&](const AgentEvent& event) {
      if (event.kind == AgentEvent::Kind::AutoRetryStart) {
        loop.abort_retry();
      }
    });
    check(!result.completed && result.error.find("取消") != std::string::npos,
          "retry: abort_retry 取消等待");
    check(provider.requests.size() == 1, "retry: 取消后不再请求");
  }

  {
    auto session = pi::session::Session::create(dir.path / "budget.jsonl", "/tmp");
    ToolRegistry tools;
    MockProvider provider;
    provider.handler = [](const ChatRequest&, const std::atomic_bool*) -> ChatResult {
      throw pi::provider::ProviderError{pi::provider::ErrorKind::ServerError, "boom", 500};
    };
    AgentOptions options;
    options.auto_retry = true;
    options.auto_retry_max = 3;
    // provider 已重试 3 次：agent 层不应再叠加。
    options.provider_retry_max = 3;
    options.auto_retry_base_ms = 1;
    AgentLoop loop(provider, session, tools, options);
    int starts = 0;
    const auto result = loop.run("hi", [&](const AgentEvent& event) {
      if (event.kind == AgentEvent::Kind::AutoRetryStart) {
        ++starts;
      }
    });
    check(!result.completed, "retry budget: 最终失败");
    check(provider.requests.size() == 1, "retry budget: provider 层用尽即停止");
    check(starts == 0, "retry budget: 不叠加 agent 重试");
  }

  {
    auto session = pi::session::Session::create(dir.path / "stream-retry.jsonl", "/tmp");
    ToolRegistry tools;
    MockProvider provider;
    provider.handler = [](const ChatRequest&, const std::atomic_bool*) -> ChatResult {
      throw pi::provider::ProviderError{pi::provider::ErrorKind::Network,
                                        "stream ended prematurely", 0, std::nullopt, false};
    };
    AgentOptions options;
    options.auto_retry = true;
    options.auto_retry_max = 3;
    // provider 的 HTTP 重试预算已用 3 次，但流解析错误并未被 provider 重试。
    options.provider_retry_max = 3;
    options.auto_retry_base_ms = 1;
    AgentLoop loop(provider, session, tools, options);
    const auto result = loop.run("hi");
    check(!result.completed, "stream retry: 最终失败");
    check(provider.requests.size() == 4, "stream retry: agent 仍重试 3 次");
  }

  {
    auto session = pi::session::Session::create(dir.path / "retry-after.jsonl", "/tmp");
    ToolRegistry tools;
    MockProvider provider;
    provider.handler = [](const ChatRequest&, const std::atomic_bool*) -> ChatResult {
      throw pi::provider::ProviderError{pi::provider::ErrorKind::RateLimit, "rate limited", 429,
                                        60};
    };
    AgentOptions options;
    options.auto_retry = true;
    options.auto_retry_max = 1;
    options.auto_retry_base_ms = 1;
    AgentLoop loop(provider, session, tools, options);
    std::int64_t delay = 0;
    const auto result = loop.run("hi", [&](const AgentEvent& event) {
      if (event.kind == AgentEvent::Kind::AutoRetryStart) {
        delay = event.retry_delay_ms;
      }
    });
    check(!result.completed, "retry after: 最终失败");
    check(delay >= 60, "retry after: 等待不早于 Retry-After");
  }
}

void test_queue_modes() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "queue.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  AgentLoop loop(provider, session, tools, AgentOptions{});
  check(loop.steering_mode() == pi::agent::QueueMode::All, "queue: steering 默认 all");
  check(loop.follow_up_mode() == pi::agent::QueueMode::All, "queue: follow-up 默认 all");
  loop.set_steering_mode(pi::agent::QueueMode::OneAtATime);
  loop.set_follow_up_mode(pi::agent::QueueMode::OneAtATime);
  check(loop.steering_mode() == pi::agent::QueueMode::OneAtATime, "queue: steering 切换");
  check(loop.follow_up_mode() == pi::agent::QueueMode::OneAtATime, "queue: follow-up 切换");
  check(pi::agent::queue_mode_from_string("") == pi::agent::QueueMode::OneAtATime,
        "queue: 空值默认逐条");
  check(pi::agent::queue_mode_from_string("all") == pi::agent::QueueMode::All,
        "queue: all 解析");
  check(pi::agent::queue_mode_from_string("one-at-a-time") == pi::agent::QueueMode::OneAtATime,
        "queue: one-at-a-time 解析");
}

void test_branch_summary_request() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "branch.jsonl", "/tmp");
  const auto root = session.append_model_change("deepseek", "deepseek-flash");
  session.append_message(pi::provider::Json{
      {"role", "user"},
      {"content",
       pi::provider::Json::array({pi::provider::Json{{"type", "text"}, {"text", "old branch"}}})},
      {"timestamp", 1}});
  session.append_branch_summary("BRANCH-CONTEXT", "root", root);

  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) { return text_reply("ok"); };
  AgentLoop loop(provider, session, tools, AgentOptions{});

  const auto result = loop.run("next", {});
  check(result.completed, "branch summary: 完成");
  check(provider.requests.size() == 1, "branch summary: 一次请求");
  std::string joined;
  for (const auto& message : provider.requests[0].messages) {
    const auto content = message.find("content");
    if (content == message.end() || !content->is_array()) {
      continue;
    }
    for (const auto& block : *content) {
      joined += block.value("text", "");
    }
  }
  check(joined.find("conversation came back from") != std::string::npos,
        "branch summary: 注入前缀");
  check(joined.find("BRANCH-CONTEXT") != std::string::npos, "branch summary: 注入内容");
}

void test_follow_up() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "follow.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;

  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return text_reply("第一段");
    }
    return text_reply("第二段");
  };

  AgentLoop loop(provider, session, tools);
  loop.follow_up("再补充一点");

  const auto result = loop.run("开始", {});

  check(result.completed, "follow: 完成");
  check(result.turns == 2, "follow: 两轮");
  check(session.size() == 4, "follow: user/assistant/follow-up/assistant");
  check(provider.requests.size() == 2, "follow: 两次请求");
  check(provider.requests[1].messages.size() == 3, "follow: 第二次请求含 follow-up");
}

void test_steering_after_text_turn() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "steer-text.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;

  int requests = 0;
  AgentLoop loop(provider, session, tools, AgentOptions{});
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    ++requests;
    if (requests == 1) {
      // 模拟文本流式输出期间到达的 steering。
      loop.steer("文本轮转向");
      return text_reply("第一段");
    }
    return text_reply("第二段");
  };

  const auto result = loop.run("开始", {});

  check(result.completed, "steer-text: 完成");
  check(result.turns == 2, "steer-text: steering 开新一轮");
  check(requests == 2, "steer-text: 两次请求");
  check(session.size() == 4, "steer-text: user/assistant/steer/assistant");
  check(loop.queued_count() == 0, "steer-text: steering 已消费");

  const auto branch = session.active_branch();
  if (branch.size() == 4) {
    check(branch[2]->message().role() == "user", "steer-text: 第三条是 steering");
    check(branch[2]->message().text() == "文本轮转向", "steer-text: steering 内容");
    check(branch[3]->message().text() == "第二段", "steer-text: 第二轮回复");
  }
}

void test_steering_before_follow_up() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "steer-follow.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;

  int requests = 0;
  AgentLoop loop(provider, session, tools, AgentOptions{});
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    ++requests;
    if (requests == 1) {
      loop.steer("先转向");
      loop.follow_up("后补充");
      return text_reply("A");
    }
    return text_reply(requests == 2 ? "B" : "C");
  };

  const auto result = loop.run("开始", {});

  check(result.completed, "steer-follow: 完成");
  check(result.turns == 3, "steer-follow: 三轮");
  check(requests == 3, "steer-follow: 三次请求");
  check(session.size() == 6, "steer-follow: 6 条消息");
  check(loop.queued_count() == 0, "steer-follow: 队列清空");

  const auto branch = session.active_branch();
  if (branch.size() == 6) {
    check(branch[2]->message().text() == "先转向", "steer-follow: steering 优先");
    check(branch[4]->message().text() == "后补充", "steer-follow: follow-up 随后");
  }
}

void test_abort() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "abort.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;

  AgentLoop loop(provider, session, tools);
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    loop.abort();
    ChatResult result = text_reply("");
    result.stop_reason = "aborted";
    return result;
  };

  const auto result = loop.run("开始", {});

  check(result.aborted, "abort: 标记中止");
  check(!result.completed, "abort: 未完成");
  check(session.size() == 2, "abort: 保留已产生的 assistant 消息");

  loop.clear_abort();
}

void test_abort_keeps_partial_message() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "abort-partial.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  AgentLoop loop(provider, session, tools);
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) -> ChatResult {
    loop.abort();
    pi::provider::ProviderError error{pi::provider::ErrorKind::Aborted, "aborted"};
    ChatResult partial;
    partial.text = "半截回答";
    partial.stop_reason = "aborted";
    error.partial = partial;
    throw error;
  };

  int message_ends = 0;
  int turn_ends = 0;
  const auto result = loop.run("开始", [&](const AgentEvent& event) {
    if (event.kind == AgentEvent::Kind::MessageEnd) {
      ++message_ends;
    } else if (event.kind == AgentEvent::Kind::TurnEnd) {
      ++turn_ends;
    }
  });
  check(result.aborted, "abort partial: 标记中止");
  check(session.size() == 2, "abort partial: 部分 assistant 消息落盘");
  check(message_ends >= 2 && turn_ends >= 1, "abort partial: 补发 message_end/turn_end");
  const auto branch = session.active_branch();
  check(!branch.empty() && branch.back()->is_message() &&
            branch.back()->message().text() == "半截回答",
        "abort partial: 内容保留");
  check(!branch.empty() && branch.back()->message().stop_reason() == "aborted",
        "abort partial: stopReason=aborted");
  loop.clear_abort();
}

void test_abort_during_tools() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "abort-tools.jsonl", "/tmp");
  ToolRegistry tools;
  auto echo = std::make_shared<MockTool>("echo");
  MockTool* echo_raw = echo.get();
  tools.add(echo);

  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) {
    return tool_reply({
        make_call(0, "call_1", "echo", R"({"text":"一"})"),
        make_call(1, "call_2", "echo", R"({"text":"二"})"),
    });
  };

  AgentLoop loop(provider, session, tools);
  echo_raw->hook = [&loop] { loop.abort(); };

  std::vector<AgentEvent> events;
  const auto result = loop.run("开始", [&](const AgentEvent& event) { events.push_back(event); });

  check(result.aborted, "abort-tools: 中止");
  check(echo_raw->calls == 1, "abort-tools: 只执行一个工具");
  check(session.size() == 4, "abort-tools: user/assistant/2×toolResult");
  check(session.active_branch()[3]->message().is_error(), "abort-tools: 剩余工具标记中止");
  check(count_events(events, AgentEvent::Kind::ToolStart) == 2, "abort-tools: 两个 ToolStart");
  check(count_events(events, AgentEvent::Kind::ToolEnd) == 2, "abort-tools: 两个 ToolEnd");
}

void test_max_turns() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "max.jsonl", "/tmp");
  ToolRegistry tools;
  auto echo = std::make_shared<MockTool>("echo");
  tools.add(echo);

  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) {
    return tool_reply({make_call(0, "call_1", "echo", R"({"text":"loop"})")});
  };

  AgentOptions options;
  options.max_turns = 3;
  AgentLoop loop(provider, session, tools, options);

  const auto result = loop.run("死循环", {});
  check(!result.completed, "max: 未完成");
  check(result.error.find("最大轮数") != std::string::npos, "max: 错误信息");
  check(result.turns == 3, "max: 轮数上限");
}

void test_unlimited_turns() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "unlimited.jsonl", "/tmp");
  ToolRegistry tools;
  tools.add(std::make_shared<MockTool>("echo"));

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    // 超过旧默认上限 50，验证默认不限轮数。
    if (requests++ < 55) {
      return tool_reply({make_call(0, "call_1", "echo", R"({"text":"loop"})")});
    }
    return text_reply("完成");
  };

  AgentOptions options; // max_turns 默认 0 = 不限
  AgentLoop loop(provider, session, tools, options);

  const auto result = loop.run("长任务", {});
  check(result.completed, "unlimited: 超过 50 轮仍完成");
  check(result.error.empty(), "unlimited: 无错误");
  check(result.turns == 56, "unlimited: 轮数正确");
}

class DeferredEchoTool final : public Tool {
public:
  explicit DeferredEchoTool(std::string name) : name_(std::move(name)) {}
  [[nodiscard]] std::string_view name() const noexcept override { return name_; }
  [[nodiscard]] std::string_view description() const noexcept override {
    return "Create a widget in the widget tracker";
  }
  [[nodiscard]] Json parameters() const override {
    return Json::parse(R"({"type":"object","properties":{}})");
  }
  [[nodiscard]] pi::agent::ToolExposure exposure() const noexcept override {
    return pi::agent::ToolExposure::Deferred;
  }
  [[nodiscard]] std::string_view namespace_name() const noexcept override { return "demo"; }
  ToolResult execute(const Json&, const ToolContext&) override {
    return ToolResult{"widget created", false, Json::object()};
  }

private:
  std::string name_;
};

void test_tool_search_activation() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "search.jsonl", "/tmp");
  ToolRegistry tools;
  tools.add(std::make_shared<MockTool>("echo"));
  tools.add(std::make_shared<DeferredEchoTool>("mcp__demo__create_widget"));
  tools.add(pi::tool::make_tool_search(tools));

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "tool_search", R"({"query":"widget"})")});
    }
    return text_reply("完成");
  };

  AgentOptions options;
  bool tools_changed = false;
  options.on_tools_changed = [&tools_changed] { tools_changed = true; };
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("找一个工具", {});
  check(result.completed, "search: 完成");
  check(provider.requests.size() == 2, "search: 两次请求");
  check(tools_changed, "search: 工具集合变化回调");

  auto names = [](const ChatRequest& request) {
    std::vector<std::string> out;
    for (const auto& spec : request.tools) {
      out.push_back(spec.name);
    }
    return out;
  };
  const auto before = names(provider.requests[0]);
  check(std::find(before.begin(), before.end(), "tool_search") != before.end(),
        "search: 首轮声明 tool_search");
  check(std::find(before.begin(), before.end(), "mcp__demo__create_widget") == before.end(),
        "search: 首轮不声明 deferred 工具");
  const auto after = names(provider.requests[1]);
  check(std::find(after.begin(), after.end(), "mcp__demo__create_widget") != after.end(),
        "search: 次轮声明已激活工具");
  check(std::find(after.begin(), after.end(), "tool_search") == after.end(),
        "search: 全部加载后隐藏 tool_search");
}

class NestedTool final : public Tool {
public:
  NestedTool(std::string name, std::string inner)
      : name_(std::move(name)), inner_(std::move(inner)) {}

  [[nodiscard]] std::string_view name() const noexcept override { return name_; }
  [[nodiscard]] std::string_view description() const noexcept override {
    return "Nested test tool";
  }
  [[nodiscard]] Json parameters() const override {
    return Json::parse(R"({"type":"object","properties":{"text":{"type":"string"}}})");
  }
  ToolResult execute(const Json& arguments, const ToolContext& context) override {
    if (!context.execute_tool) {
      return ToolResult{"nested unavailable", true, Json::object()};
    }
    const ToolResult inner =
        context.execute_tool(inner_, Json{{"text", arguments.value("text", "")}}, {});
    return ToolResult{"outer: " + inner.text, inner.is_error, Json::object()};
  }

private:
  std::string name_;
  std::string inner_;
};

class RecursiveTool final : public Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "recurse"; }
  [[nodiscard]] std::string_view description() const noexcept override { return "Recursive test"; }
  [[nodiscard]] Json parameters() const override {
    return Json::parse(R"({"type":"object","properties":{}})");
  }
  ToolResult execute(const Json&, const ToolContext& context) override {
    if (!context.execute_tool) {
      return ToolResult{"nested unavailable", true, Json::object()};
    }
    return context.execute_tool("recurse", Json::object(), {});
  }
};

void test_nested_tool_calls() {
  {
    TempDir dir;
    auto session = pi::session::Session::create(dir.path / "nested.jsonl", "/tmp");
    ToolRegistry tools;
    tools.add(std::make_shared<MockTool>("echo"));
    tools.add(std::make_shared<NestedTool>("outer", "echo"));

    MockProvider provider;
    int requests = 0;
    provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
      if (requests++ == 0) {
        return tool_reply({make_call(0, "call_1", "outer", R"({"text":"hi"})")});
      }
      return text_reply("完成");
    };

    AgentLoop loop(provider, session, tools);
    const auto result = loop.run("嵌套", {});
    check(result.completed, "nested: 完成");

    const auto branch = session.active_branch();
    const pi::session::Entry* tool_entry = nullptr;
    for (const auto* entry : branch) {
      if (entry->is_message() && entry->message().role() == "toolResult") {
        tool_entry = entry;
      }
    }
    check(tool_entry != nullptr, "nested: 找到 toolResult");
    if (tool_entry == nullptr) {
      return;
    }
    const auto& message = tool_entry->message().raw();
    check(message.contains("nestedCalls"), "nested: 写入 nestedCalls");
    check(message.value("durationMs", std::int64_t{-1}) >= 0, "nested: toolResult 耗时");
    const auto& nested = message["nestedCalls"];
    check(nested.value("complete", false), "nested: complete");
    check(nested["calls"].size() == 1, "nested: 一次嵌套调用");
    check(nested["calls"][0].value("name", "") == "echo", "nested: 调用 inner");
    check(nested["calls"][0].value("status", "") == "ok", "nested: 状态 ok");
    check(nested["calls"][0].value("durationMs", std::int64_t{-1}) >= 0,
          "nested: 记录耗时");
  }
  {
    TempDir dir;
    auto session = pi::session::Session::create(dir.path / "recursive.jsonl", "/tmp");
    ToolRegistry tools;
    tools.add(std::make_shared<RecursiveTool>());

    MockProvider provider;
    int requests = 0;
    provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
      if (requests++ == 0) {
        return tool_reply({make_call(0, "call_1", "recurse", "{}")});
      }
      return text_reply("完成");
    };

    AgentLoop loop(provider, session, tools);
    const auto result = loop.run("递归", {});
    check(result.completed, "nested: 递归后仍完成");
    const auto branch = session.active_branch();
    const pi::session::Entry* tool_entry = nullptr;
    for (const auto* entry : branch) {
      if (entry->is_message() && entry->message().role() == "toolResult") {
        tool_entry = entry;
      }
    }
    check(tool_entry != nullptr, "nested: 递归 toolResult");
    if (tool_entry != nullptr) {
      const auto& message = tool_entry->message().raw();
      check(message.contains("nestedCalls"), "nested: 递归记录");
      check(!message["nestedCalls"].value("complete", true), "nested: 深度超限标记不完整");
    }
  }
}

class WeatherTool final : public Tool {
public:
  [[nodiscard]] std::string_view name() const noexcept override { return "get_weather"; }
  [[nodiscard]] std::string_view description() const noexcept override {
    return "查询指定城市的天气";
  }
  [[nodiscard]] Json parameters() const override {
    return Json::parse(
        R"({"type":"object","properties":{"city":{"type":"string","description":"城市名"}},"required":["city"]})");
  }
  ToolResult execute(const Json& arguments, const ToolContext&) override {
    const std::string city = arguments.value("city", "未知");
    return ToolResult{city + "：晴，25°C", false, Json::object()};
  }
};

bool has_tool_result(const pi::session::Session& session) {
  for (const auto& entry : session.entries()) {
    if (entry.is_message() && entry.message().role() == "toolResult") {
      return true;
    }
  }
  return false;
}

// 检测同一批工具是否真的并发：进入 execute 后等 500ms 看是否有第二个工具同时活跃。
struct OverlapProbe {
  std::mutex mutex;
  std::condition_variable cv;
  int active = 0;
  int max_active = 0;

  void enter() {
    std::lock_guard lock(mutex);
    ++active;
    max_active = std::max(max_active, active);
    cv.notify_all();
  }
  void wait_peer() {
    std::unique_lock lock(mutex);
    cv.wait_for(lock, std::chrono::milliseconds(500), [this] { return active >= 2; });
  }
  void leave() {
    std::lock_guard lock(mutex);
    --active;
  }
};

std::shared_ptr<MockTool> make_probed_tool(const std::string& name, OverlapProbe& probe,
                                           ToolExecutionMode mode) {
  auto tool = std::make_shared<MockTool>(name);
  tool->mode = mode;
  tool->hook = [&probe] {
    probe.enter();
    probe.wait_peer();
    probe.leave();
  };
  return tool;
}

void test_tool_updates() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "updates.jsonl", "/tmp");
  ToolRegistry tools;
  auto echo = std::make_shared<MockTool>("echo");
  echo->stream_updates = true;
  tools.add(echo);

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "echo", R"({"text":"hi"})")});
    }
    return text_reply("完成");
  };

  AgentLoop loop(provider, session, tools);
  std::vector<AgentEvent> events;
  const auto result = loop.run("stream", [&](const AgentEvent& event) { events.push_back(event); });
  check(result.completed, "updates: 完成");
  check(count_events(events, AgentEvent::Kind::ToolUpdate) == 2, "updates: 两个增量事件");

  std::vector<AgentEvent::Kind> order;
  std::string chunks;
  for (const auto& event : events) {
    if (event.kind == AgentEvent::Kind::ToolStart || event.kind == AgentEvent::Kind::ToolUpdate ||
        event.kind == AgentEvent::Kind::ToolEnd) {
      order.push_back(event.kind);
    }
    if (event.kind == AgentEvent::Kind::ToolUpdate) {
      chunks += event.text;
      check(event.tool_call_id == "call_1" && event.tool_name == "echo", "updates: 事件字段");
    }
  }
  check(chunks == "part1\npart2\n", "updates: 增量内容");
  check(order.size() == 4 && order[0] == AgentEvent::Kind::ToolStart &&
            order[1] == AgentEvent::Kind::ToolUpdate && order[2] == AgentEvent::Kind::ToolUpdate &&
            order[3] == AgentEvent::Kind::ToolEnd,
        "updates: 事件顺序");

  const AgentEvent update = [&] {
    for (const auto& event : events) {
      if (event.kind == AgentEvent::Kind::ToolUpdate) {
        return event;
      }
    }
    return AgentEvent{};
  }();
  const Json json = agent_event_to_json(update);
  check(json.value("type", "") == "tool_execution_update", "updates: JSON 类型");
  check(json.value("text", "") == "part1\n", "updates: JSON text");
  check(json["partialResult"]["content"][0]["text"] == "part1\n", "updates: JSON partialResult");
}

void test_permission_gate() {
  using pi::agent::PermissionMode;
  using pi::agent::PermissionPolicy;

  PermissionPolicy policy;
  policy.rules.push_back({"bash", PermissionMode::Ask});
  policy.rules.push_back({"mcp__*", PermissionMode::Deny});
  policy.rules.push_back({"read", PermissionMode::Allow});
  std::string matched;
  check(policy.resolve("bash", &matched) == PermissionMode::Ask && matched == "bash",
        "permission: ask 规则");
  check(policy.resolve("mcp__x__y") == PermissionMode::Deny, "permission: glob deny");
  check(policy.resolve("edit") == PermissionMode::Allow, "permission: 默认 allow");

  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "permissions.jsonl", "/tmp");
  ToolRegistry tools;
  auto echo = std::make_shared<MockTool>("echo");
  MockTool* echo_raw = echo.get();
  tools.add(echo);

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "echo", R"({"text":"hi"})")});
    }
    return text_reply("完成");
  };

  AgentOptions options;
  options.permission.rules.push_back({"echo", PermissionMode::Deny});
  AgentLoop loop(provider, session, tools, options);
  auto result = loop.run("deny", {});
  check(result.completed, "permission: deny 后继续完成");
  check(echo_raw->calls == 0, "permission: deny 不执行工具");
  check(session.active_branch()[2]->message().is_error(), "permission: deny 结果为错误");
  check(session.active_branch()[2]->message().text().find("权限策略拒绝") != std::string::npos,
        "permission: deny 文案");
}

void test_permission_ask() {
  using pi::agent::PermissionMode;

  TempDir denied_dir;
  auto denied_session = pi::session::Session::create(denied_dir.path / "ask-deny.jsonl", "/tmp");
  ToolRegistry denied_tools;
  auto denied_echo = std::make_shared<MockTool>("echo");
  MockTool* denied_raw = denied_echo.get();
  denied_tools.add(denied_echo);

  MockProvider denied_provider;
  int denied_requests = 0;
  denied_provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (denied_requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "echo", R"({"text":"hi"})")});
    }
    return text_reply("完成");
  };

  AgentOptions denied_options;
  denied_options.permission.rules.push_back({"echo", PermissionMode::Ask});
  bool asked = false;
  denied_options.confirm_tool = [&](const std::string& tool, const Json&, const std::string&,
                                    const std::atomic_bool*) {
    asked = tool == "echo";
    return false;
  };
  AgentLoop denied_loop(denied_provider, denied_session, denied_tools, denied_options);
  auto result = denied_loop.run("ask", {});
  check(result.completed && asked, "permission: ask 调用确认回调");
  check(denied_raw->calls == 0, "permission: ask 拒绝后不执行");
  check(denied_session.active_branch()[2]->message().text().find("用户拒绝") != std::string::npos,
        "permission: 用户拒绝文案");

  TempDir allowed_dir;
  auto allowed_session = pi::session::Session::create(allowed_dir.path / "ask-allow.jsonl", "/tmp");
  ToolRegistry allowed_tools;
  auto allowed_echo = std::make_shared<MockTool>("echo");
  MockTool* allowed_raw = allowed_echo.get();
  allowed_tools.add(allowed_echo);

  MockProvider allowed_provider;
  int allowed_requests = 0;
  allowed_provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (allowed_requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "echo", R"({"text":"hi"})")});
    }
    return text_reply("完成");
  };

  AgentOptions allowed_options;
  allowed_options.permission.rules.push_back({"echo", PermissionMode::Ask});
  allowed_options.confirm_tool = [](const std::string&, const Json&, const std::string&,
                                    const std::atomic_bool*) { return true; };
  AgentLoop allowed_loop(allowed_provider, allowed_session, allowed_tools, allowed_options);
  result = allowed_loop.run("ask allow", {});
  check(result.completed && allowed_raw->calls == 1, "permission: ask 允许后执行");
}

void test_before_provider_headers_hook() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "headers.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) {
    return text_reply("ok");
  };
  AgentOptions options;
  options.before_provider_headers = [](std::vector<std::string>& headers) {
    headers.push_back("X-Test: 1");
  };
  AgentLoop loop(provider, session, tools, options);
  (void)loop.run("hi");
  check(provider.requests.size() == 1, "headers: 一次请求");
  if (!provider.requests.empty()) {
    check(provider.requests[0].extra_headers.size() == 1 &&
              provider.requests[0].extra_headers[0] == "X-Test: 1",
          "headers: 回调注入请求头");
  }
}

void test_before_agent_start_hook() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "before-start.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) { return text_reply("ok"); };

  AgentOptions options;
  options.before_agent_start = [](const std::string& prompt) {
    return std::optional<std::string>{prompt + " [rewritten]"};
  };
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("原始输入");
  check(result.completed, "before_agent_start: 完成");
  check(provider.requests.size() == 1, "before_agent_start: 一次请求");
  if (!provider.requests.empty() && !provider.requests[0].messages.empty()) {
    check(provider.requests[0].messages.back()["content"][0]["text"] ==
              "原始输入 [rewritten]",
          "before_agent_start: prompt 被改写");
  }

  TempDir reject_dir;
  auto reject_session =
      pi::session::Session::create(reject_dir.path / "before-start-reject.jsonl", "/tmp");
  MockProvider reject_provider;
  reject_provider.handler = [](const ChatRequest&, const std::atomic_bool*) {
    return text_reply("不该被调用");
  };
  AgentOptions reject_options;
  reject_options.before_agent_start = [](const std::string&) {
    return std::optional<std::string>{};
  };
  AgentLoop reject_loop(reject_provider, reject_session, tools, reject_options);
  const auto rejected = reject_loop.run("拒绝");
  check(!rejected.completed && !rejected.error.empty(), "before_agent_start: 可拒绝输入");
  check(reject_provider.requests.empty(), "before_agent_start: 拒绝后不发请求");
}

void test_error_stop_reason() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "error-stop.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) {
    ChatResult result = text_reply("半截回答");
    result.stop_reason = "error";
    return result;
  };
  AgentLoop loop(provider, session, tools, AgentOptions{});

  std::vector<AgentEvent> events;
  const auto result = loop.run("x", [&](const AgentEvent& event) { events.push_back(event); });

  check(!result.completed && !result.aborted, "error stop: 不算完成");
  check(!result.error.empty(), "error stop: 返回错误");
  check(count_events(events, AgentEvent::Kind::TurnEnd) == 1, "error stop: 仍发 turn_end");
  check(count_events(events, AgentEvent::Kind::AgentEnd) == 1, "error stop: agent_end 一次");
  if (!events.empty()) {
    check(events.back().kind == AgentEvent::Kind::AgentEnd && events.back().reason == "error",
          "error stop: agent_end 原因是 error");
  }
}

void test_content_filter_stop_reason() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "filter.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) {
    ChatResult result = text_reply("被过滤");
    result.stop_reason = "content_filter";
    return result;
  };
  AgentLoop loop(provider, session, tools, AgentOptions{});

  const auto result = loop.run("x");
  check(!result.completed && !result.aborted && !result.error.empty(),
        "content_filter: 视为错误");
  check(result.error.find("content_filter") != std::string::npos,
        "content_filter: 错误文本带原因");
}

void test_truncated_tool_calls_not_executed() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "truncated.jsonl", "/tmp");
  ToolRegistry tools;
  auto echo = std::make_shared<MockTool>("echo");
  MockTool* echo_raw = echo.get();
  tools.add(echo);

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      ChatResult result = tool_reply({make_call(0, "call_1", "echo", R"({"text":"一"})")});
      result.stop_reason = "length";
      result.text = "开始调用";
      return result;
    }
    return text_reply("已重发");
  };
  AgentLoop loop(provider, session, tools, AgentOptions{});

  std::vector<AgentEvent> events;
  const auto result = loop.run("x", [&](const AgentEvent& event) { events.push_back(event); });

  check(result.completed, "truncated: 最终完成");
  check(echo_raw->calls == 0, "truncated: 不执行被截断的工具");
  check(provider.requests.size() == 2, "truncated: 让模型重发");
  check(count_events(events, AgentEvent::Kind::ToolStart) == 1, "truncated: 发 ToolStart");
  check(count_events(events, AgentEvent::Kind::ToolEnd) == 1, "truncated: 发 ToolEnd");
  check(count_events(events, AgentEvent::Kind::TurnEnd) == 2, "truncated: 两轮 turn_end");

  check(session.size() == 4, "truncated: 会话四条");
  const auto branch = session.active_branch();
  if (branch.size() == 4) {
    check(branch[2]->message().is_error(), "truncated: 工具结果是错误");
    check(branch[2]->message().text().find("not executed") != std::string::npos,
          "truncated: 错误文本说明未执行");
  }
  check(provider.requests.size() == 2 &&
            provider.requests[1].messages.back().value("role", "") == "toolResult",
        "truncated: 错误结果进入下一次请求");
}

void test_aborted_stop_reason_emits_turn_end() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "aborted-stop.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) {
    ChatResult result = text_reply("中止前");
    result.stop_reason = "aborted";
    return result;
  };
  AgentLoop loop(provider, session, tools, AgentOptions{});

  std::vector<AgentEvent> events;
  const auto result = loop.run("x", [&](const AgentEvent& event) { events.push_back(event); });

  check(result.aborted && !result.completed, "aborted stop: 标记中止");
  check(count_events(events, AgentEvent::Kind::TurnEnd) == 1, "aborted stop: 补 turn_end");
}

void test_session_message_projection() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "projection.jsonl", "/tmp");
  const std::string user_id = session.append_message(Json{
      {"role", "user"},
      {"content", Json::array({Json{{"type", "text"}, {"text", "原始问题"}}})},
      {"timestamp", 1}});
  session.append(Json{{"type", "custom_message"},
                      {"customType", "note"},
                      {"content", "扩展注入"},
                      {"display", false}});
  session.append(Json{{"type", "context_edit"},
                      {"targetId", user_id},
                      {"replacement", Json{{"content", Json::array({Json{{"type", "text"},
                                                                       {"text", "改写后"}}})}}}});
  session.append_message(Json{{"role", "bashExecution"},
                              {"command", "ls"},
                              {"output", "a.txt"},
                              {"exitCode", 0},
                              {"cancelled", false},
                              {"truncated", false},
                              {"timestamp", 2}});
  session.append_message(Json{{"role", "bashExecution"},
                              {"command", "secret"},
                              {"output", "hidden"},
                              {"exitCode", 0},
                              {"excludeFromContext", true},
                              {"timestamp", 2}});
  session.append_message(Json{
      {"role", "assistant"},
      {"content", Json::array({Json{{"type", "text"}, {"text", "上一条回答"}}})},
      {"timestamp", 3}});

  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) {
    return text_reply("继续");
  };
  AgentLoop loop(provider, session, tools, AgentOptions{});
  const auto result = loop.run("新问题");
  check(result.completed, "projection: 完成");
  check(provider.requests.size() == 1, "projection: 一次请求");
  const auto& messages = provider.requests[0].messages;
  check(messages.size() == 5, "projection: user/custom/bash/assistant/user");
  if (messages.size() == 5) {
    check(messages[0]["content"][0]["text"] == "改写后", "projection: context_edit 改写 user");
    check(messages[1]["role"] == "user" && messages[1]["content"][0]["text"] == "扩展注入",
          "projection: custom_message → user");
    check(messages[2]["role"] == "user" &&
              messages[2]["content"][0]["text"].get<std::string>().find("Ran `ls`") == 0,
          "projection: bashExecution → user 文本");
    check(messages[2]["content"][0]["text"].get<std::string>().find("a.txt") !=
              std::string::npos,
          "projection: bash 输出进入上下文");
    check(messages[3]["role"] == "assistant", "projection: assistant 保留");
    check(messages[4]["role"] == "user" && messages[4]["content"][0]["text"] == "新问题",
          "projection: 新 user 在末尾");
    bool leaked = false;
    for (const auto& message : messages) {
      if (message.dump().find("secret") != std::string::npos ||
          message.dump().find("hidden") != std::string::npos) {
        leaked = true;
      }
    }
    check(!leaked, "projection: excludeFromContext 的 bashExecution 不进入上下文");
  }
}

void test_context_edit_remove() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "edit-remove.jsonl", "/tmp");
  const std::string user_id = session.append_message(Json{
      {"role", "user"},
      {"content", Json::array({Json{{"type", "text"}, {"text", "删掉我"}}})},
      {"timestamp", 1}});
  session.append(Json{{"type", "context_edit"},
                      {"targetId", user_id},
                      {"replacement", nullptr}});

  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) {
    return text_reply("ok");
  };
  AgentLoop loop(provider, session, tools, AgentOptions{});
  (void)loop.run("新问题");
  check(provider.requests.size() == 1, "context_edit remove: 一次请求");
  if (!provider.requests.empty()) {
    check(provider.requests[0].messages.size() == 1, "context_edit remove: 移除目标 user");
    check(provider.requests[0].messages[0]["content"][0]["text"] == "新问题",
          "context_edit remove: 只留下新 user");
  }
}

void test_usage_cost() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "cost.jsonl", "/tmp");
  ToolRegistry tools;
  MockProvider provider;
  provider.handler = [](const ChatRequest&, const std::atomic_bool*) {
    ChatResult result = text_reply("ok");
    result.usage.input_tokens = 1'000'000;
    result.usage.output_tokens = 500'000;
    result.usage.cache_read_tokens = 250'000;
    result.usage.total_tokens = 1'750'000;
    return result;
  };

  AgentOptions options;
  options.cost_rates = pi::provider::CostRates{1.5, 2.5, 0.1, 0.2};
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("计费", {});
  check(result.completed, "cost: 完成");

  const auto branch = session.active_branch();
  check(branch.size() == 2, "cost: 会话两条");
  if (branch.size() == 2) {
    const auto& usage = branch[1]->message().raw()["usage"];
    check(usage["cost"].is_object(), "cost: usage.cost 对象");
    check(std::abs(usage["cost"].value("input", 0.0) - 1.5) < 1e-9, "cost: agent input");
    check(std::abs(usage["cost"].value("output", 0.0) - 1.25) < 1e-9, "cost: agent output");
    check(std::abs(usage["cost"].value("cacheRead", 0.0) - 0.025) < 1e-9, "cost: agent cacheRead");
    check(std::abs(usage["cost"].value("total", 0.0) - 2.775) < 1e-9, "cost: agent total");
  }
}

void test_parallel_tool_batch() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "parallel.jsonl", "/tmp");
  ToolRegistry tools;
  OverlapProbe probe;
  auto alpha = make_probed_tool("alpha", probe, ToolExecutionMode::Parallel);
  auto beta = make_probed_tool("beta", probe, ToolExecutionMode::Parallel);
  MockTool* alpha_raw = alpha.get();
  MockTool* beta_raw = beta.get();
  tools.add(alpha);
  tools.add(beta);

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "alpha", R"({"text":"一"})"),
                         make_call(1, "call_2", "beta", R"({"text":"二"})")});
    }
    return text_reply("完成");
  };

  AgentLoop loop(provider, session, tools, AgentOptions{});
  std::vector<AgentEvent> events;
  const auto result = loop.run("并行", [&](const AgentEvent& event) { events.push_back(event); });

  check(result.completed, "parallel: 完成");
  check(alpha_raw->calls == 1 && beta_raw->calls == 1, "parallel: 两个工具都执行");
  check(probe.max_active == 2, "parallel: 两个工具并发执行");

  const auto branch = session.active_branch();
  check(session.size() == 5, "parallel: user/assistant/2×toolResult/assistant");
  if (branch.size() == 5) {
    check(branch[2]->message().text() == "echo: 一", "parallel: 结果顺序与 toolCall 一致");
    check(branch[3]->message().text() == "echo: 二", "parallel: 第二个结果顺序");
  }

  check(count_events(events, AgentEvent::Kind::ToolStart) == 2, "parallel: 两个 ToolStart");
  check(count_events(events, AgentEvent::Kind::ToolEnd) == 2, "parallel: 两个 ToolEnd");
  std::size_t last_start = 0;
  std::size_t first_end = events.size();
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].kind == AgentEvent::Kind::ToolStart) {
      last_start = i;
    }
    if (events[i].kind == AgentEvent::Kind::ToolEnd && first_end == events.size()) {
      first_end = i;
    }
  }
  check(last_start < first_end, "parallel: 先派发整批 ToolStart，再收尾 ToolEnd");
}

void test_sequential_tool_batch() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "sequential.jsonl", "/tmp");
  ToolRegistry tools;
  OverlapProbe probe;
  tools.add(make_probed_tool("alpha", probe, ToolExecutionMode::Parallel));
  tools.add(make_probed_tool("beta", probe, ToolExecutionMode::Parallel));

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "alpha", R"({"text":"一"})"),
                         make_call(1, "call_2", "beta", R"({"text":"二"})")});
    }
    return text_reply("完成");
  };

  AgentOptions options;
  options.tool_execution = ToolExecutionMode::Sequential;
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("串行", {});

  check(result.completed, "sequential: 完成");
  check(probe.max_active == 1, "sequential: 不并发");
}

void test_mixed_batch_stays_sequential() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "mixed.jsonl", "/tmp");
  ToolRegistry tools;
  OverlapProbe probe;
  tools.add(make_probed_tool("alpha", probe, ToolExecutionMode::Parallel));
  tools.add(make_probed_tool("gamma", probe, ToolExecutionMode::Sequential));

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "alpha", R"({"text":"一"})"),
                         make_call(1, "call_2", "gamma", R"({"text":"二"})")});
    }
    return text_reply("完成");
  };

  AgentLoop loop(provider, session, tools, AgentOptions{});
  const auto result = loop.run("混合", {});

  check(result.completed, "mixed: 完成");
  check(probe.max_active == 1, "mixed: 含串行工具时整批串行");
}

void test_parallel_before_hook_denial() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "deny.jsonl", "/tmp");
  ToolRegistry tools;
  OverlapProbe probe;
  auto alpha = make_probed_tool("alpha", probe, ToolExecutionMode::Parallel);
  auto beta = make_probed_tool("beta", probe, ToolExecutionMode::Parallel);
  MockTool* beta_raw = beta.get();
  tools.add(alpha);
  tools.add(beta);

  MockProvider provider;
  int requests = 0;
  provider.handler = [&](const ChatRequest&, const std::atomic_bool*) {
    if (requests++ == 0) {
      return tool_reply({make_call(0, "call_1", "alpha", R"({"text":"一"})"),
                         make_call(1, "call_2", "beta", R"({"text":"二"})")});
    }
    return text_reply("完成");
  };

  AgentOptions options;
  options.before_tool = [](const std::string& tool, const Json&) -> std::optional<std::string> {
    if (tool == "beta") {
      return "被策略拒绝";
    }
    return std::nullopt;
  };
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("拒绝", {});

  check(result.completed, "deny: 完成");
  check(beta_raw->calls == 0, "deny: 被拒绝的工具不执行");
  const auto branch = session.active_branch();
  check(branch.size() == 5, "deny: 会话完整");
  if (branch.size() == 5) {
    check(!branch[2]->message().is_error(), "deny: 第一个工具正常");
    check(branch[3]->message().is_error(), "deny: 第二个工具标记错误");
    check(branch[3]->message().text() == "被策略拒绝", "deny: 拒绝原因");
  }
}

void test_live_agent() try {
  const char* key = std::getenv("DEEPSEEK_API_KEY");
  const char* enabled = std::getenv("PITH_LIVE_TESTS");
  if (key == nullptr || *key == '\0' || enabled == nullptr || std::string_view{enabled} != "1") {
    std::printf("SKIP: 未设置 DEEPSEEK_API_KEY 或 PITH_LIVE_TESTS=1，跳过真实 agent 测试\n");
    return;
  }

  pi::provider::Config config;
  config.api_key = key;
  config.model = "deepseek-flash";
  config.timeout_ms = 180000;

  // OpenAI 兼容端点：多轮工具闭环
  {
    TempDir dir;
    auto session = pi::session::Session::create(dir.path / "live-openai.jsonl", "/tmp");
    ToolRegistry tools;
    tools.add(std::make_shared<WeatherTool>());

    auto provider = pi::provider::make_openai_provider(config);
    AgentOptions options;
    options.system = "必须调用 get_weather 工具回答天气问题，不要直接编造。";
    options.thinking = false;
    options.max_tokens = 512;
    AgentLoop loop(*provider, session, tools, options);

    const auto start = std::chrono::steady_clock::now();
    const auto result = loop.run("北京现在天气怎么样？请调用 get_weather。");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();

    check(result.completed, "live agent openai: 完成");
    check(result.turns >= 2, "live agent openai: 至少两轮");
    check(has_tool_result(session), "live agent openai: 产生 toolResult");
    const auto branch = session.active_branch();
    check(!branch.empty() && !branch.back()->message().text().empty(),
          "live agent openai: 最终文本非空");
    std::printf("live agent openai（%lld ms，%d 轮）：%s\n", static_cast<long long>(ms),
                result.turns, branch.empty() ? "-" : branch.back()->message().text().c_str());
  }

  // Anthropic 兼容端点：thinking + 工具闭环。DeepSeek key 不能用于 Anthropic，
  // 未单独提供 ANTHROPIC_API_KEY 时跳过，避免 404 让整个测试进程异常退出。
  if (const char* anthropic_key = std::getenv("ANTHROPIC_API_KEY");
      anthropic_key != nullptr && *anthropic_key != '\0') {
    pi::provider::Config anthropic_config = config;
    anthropic_config.api_key = anthropic_key;
    if (const char* model = std::getenv("PITH_LIVE_ANTHROPIC_MODEL");
        model != nullptr && *model != '\0') {
      anthropic_config.model = model;
    } else {
      anthropic_config.model = "claude-sonnet-4-5-20250929";
    }

    TempDir dir;
    auto session = pi::session::Session::create(dir.path / "live-anthropic.jsonl", "/tmp");
    ToolRegistry tools;
    tools.add(std::make_shared<WeatherTool>());

    auto provider = pi::provider::make_anthropic_provider(anthropic_config);
    AgentOptions options;
    options.system = "必须调用 get_weather 工具回答天气问题，不要直接编造。";
    options.thinking = true;
    options.effort = "low";
    options.max_tokens = 1024;
    AgentLoop loop(*provider, session, tools, options);

    const auto result = loop.run("上海现在天气怎么样？请调用 get_weather。");

    check(result.completed, "live agent anthropic: 完成");
    check(result.turns >= 2, "live agent anthropic: 至少两轮");
    check(has_tool_result(session), "live agent anthropic: 产生 toolResult");

    bool has_thinking = false;
    for (const auto& entry : session.entries()) {
      if (entry.is_message()) {
        for (const auto& block : entry.message().blocks()) {
          if (block.type() == "thinking") {
            has_thinking = true;
          }
        }
      }
    }
    check(has_thinking, "live agent anthropic: 会话记录 thinking");
    const auto branch = session.active_branch();
    std::printf("live agent anthropic（%d 轮）：%s\n", result.turns,
                branch.empty() ? "-" : branch.back()->message().text().c_str());
  } else {
    std::printf("SKIP: 未设置 ANTHROPIC_API_KEY，跳过 Anthropic 真实 agent 测试\n");
  }
} catch (const std::exception& error) {
  std::fprintf(stderr, "live agent: 真实 API 测试异常: %s\n", error.what());
  check(false, "live agent: 真实 API 调用未抛未捕获异常");
}

} // namespace

int main() {
  test_single_turn();
  test_before_provider_request();
  test_context_hook();
  test_event_observer();
  test_intercept_tool();
  test_tool_round_trip();
  test_unknown_tool();
  test_bad_arguments();
  test_clear_queue();
  test_steering_does_not_interrupt_tools();
  test_steering_after_text_turn();
  test_steering_before_follow_up();
  test_image_input();
  test_auto_retry();
  test_queue_modes();
  test_branch_summary_request();
  test_follow_up();
  test_abort();
  test_abort_keeps_partial_message();
  test_abort_during_tools();
  test_max_turns();
  test_unlimited_turns();
  test_tool_search_activation();
  test_nested_tool_calls();
  test_before_provider_headers_hook();
  test_before_agent_start_hook();
  test_error_stop_reason();
  test_content_filter_stop_reason();
  test_truncated_tool_calls_not_executed();
  test_aborted_stop_reason_emits_turn_end();
  test_session_message_projection();
  test_context_edit_remove();
  test_usage_cost();
  test_tool_updates();
  test_permission_gate();
  test_permission_ask();
  test_parallel_tool_batch();
  test_sequential_tool_batch();
  test_mixed_batch_stays_sequential();
  test_parallel_before_hook_denial();
  test_live_agent();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("agent: all checks passed");
  return 0;
}
