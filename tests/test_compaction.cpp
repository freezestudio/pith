#include "agent/event_json.hpp"
#include "base/fs.hpp"
#include "agent/loop.hpp"
#include "context/compaction.hpp"
#include "context/tokens.hpp"
#include "provider/types.hpp"
#include "session/store.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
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
using pi::context::CompactionSettings;
using pi::provider::ChatRequest;
using pi::provider::ChatResult;
using pi::provider::StreamEvent;

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-compaction-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

Json user_message(std::string text) {
  return Json{{"role", "user"},
              {"content", Json::array({Json{{"type", "text"}, {"text", std::move(text)}}})},
              {"timestamp", 1}};
}

Json assistant_message(std::string text, std::string stop_reason = "stop") {
  return Json{{"role", "assistant"},
              {"content", Json::array({Json{{"type", "text"}, {"text", std::move(text)}}})},
              {"stopReason", stop_reason},
              {"timestamp", 1}};
}

class ScriptedProvider final : public pi::provider::Provider {
public:
  using Handler = std::function<ChatResult(const ChatRequest&)>;
  Handler handler;

  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }

  ChatResult chat(const ChatRequest& request, const pi::provider::EventCallback& on_event,
                  const std::atomic_bool*) override {
    requests.push_back(request);
    ChatResult result = handler(request);
    if (on_event && !result.text.empty()) {
      StreamEvent delta;
      delta.kind = StreamEvent::Kind::TextDelta;
      delta.text = result.text;
      on_event(delta);
    }
    if (on_event) {
      StreamEvent stop;
      stop.kind = StreamEvent::Kind::Stop;
      stop.stop_reason = result.stop_reason;
      on_event(stop);
    }
    return result;
  }

  std::vector<ChatRequest> requests;
};

bool is_summary_request(const ChatRequest& request) {
  return request.system.find("context summarization assistant") != std::string::npos;
}

ChatResult summary_result() {
  ChatResult result;
  result.text = "## Goal\n完成测试";
  result.stop_reason = "stop";
  result.usage.input_tokens = 30;
  result.usage.output_tokens = 10;
  result.usage.total_tokens = 40;
  return result;
}

void test_estimate() {
  std::vector<Json> messages;
  messages.push_back(user_message("hello"));
  const auto estimate = pi::context::estimate_context_tokens(messages, "system", {});
  check(estimate.tokens > 0 && estimate.usage_tokens == 0, "estimate: 无 usage 时走字符估算");
  check(estimate.tokens == estimate.trailing_tokens, "estimate: trailing 等于总量");

  Json assistant = assistant_message("world");
  assistant["usage"] = Json{{"input", 100}, {"output", 20}, {"totalTokens", 120}};
  messages.push_back(assistant);
  messages.push_back(user_message("next"));
  const auto with_usage = pi::context::estimate_context_tokens(messages, "", {});
  check(with_usage.usage_tokens == 120, "estimate: 使用最近 usage");
  check(with_usage.trailing_tokens == pi::context::estimate_message_tokens(messages.back()),
        "estimate: trailing 不重复计 system/tools");
  check(with_usage.tokens == 120 + with_usage.trailing_tokens, "estimate: usage + trailing");
}

void test_single_turn_split_compaction() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "single-turn.jsonl", pi::fs::to_utf8(dir.path));
  session.append_message(user_message("一个很长的单轮任务"));
  const std::string assistant_id = session.append_message(assistant_message("已经完成一半"));

  ScriptedProvider provider;
  provider.handler = [](const ChatRequest&) { return summary_result(); };
  CompactionSettings settings;
  settings.enabled = true;
  settings.context_window = 10000;
  settings.keep_recent_tokens = 1;

  const auto result = pi::context::compact_session(session, provider, settings, "", 500);
  check(result.compacted, "single-turn: 可以压缩");
  check(result.first_kept_entry_id == assistant_id, "single-turn: 保留 assistant 起");
  check(!result.summary.empty(), "single-turn: 有摘要");
  check(provider.requests.size() == 1, "single-turn: 一次摘要请求");
  if (!provider.requests.empty()) {
    const std::string prompt =
        provider.requests[0].messages.back()["content"][0]["text"].get<std::string>();
    check(prompt.find("partially retained") != std::string::npos,
          "single-turn: 摘要提示说明 split-turn");
  }
  check(session.size() == 3, "single-turn: 追加 compaction entry");
  const auto path = session.context_path();
  check(!path.empty() && path.front()->is("compaction"), "single-turn: 上下文以 compaction 开头");
}

void test_compact_session() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "s.jsonl", pi::fs::to_utf8(dir.path));

  std::vector<std::string> user_ids;
  for (int i = 0; i < 6; ++i) {
    user_ids.push_back(session.append_message(user_message("user message " + std::to_string(i))));
    session.append_message(assistant_message("assistant reply " + std::to_string(i)));
  }

  ScriptedProvider provider;
  provider.handler = [](const ChatRequest&) { return summary_result(); };

  CompactionSettings settings;
  settings.enabled = true;
  settings.context_window = 10000;
  settings.keep_recent_tokens = 8;
  settings.cost_rates = pi::provider::CostRates{1.0, 2.0, 0.0, 0.0};

  const auto result = pi::context::compact_session(session, provider, settings, "", 500);
  check(result.compacted, "compact: 成功");
  check(!result.summary.empty(), "compact: 有摘要");
  check(result.tokens_before == 500, "compact: tokensBefore");
  check(provider.requests.size() == 1 && is_summary_request(provider.requests[0]),
        "compact: 摘要请求 system");
  check(result.first_kept_entry_id == user_ids[4] || result.first_kept_entry_id == user_ids[5],
        "compact: 切在 user message");
  check(std::abs(result.usage.value("cost", Json::object()).value("total", 0.0) - 0.00005) < 1e-12,
        "compact: 摘要 usage 计入成本");

  const auto path = session.context_path();
  check(!path.empty() && path.front()->is("compaction"),
        "compact: context_path 以 compaction 开头");
  check(path.size() > 1 && path[1]->id() == result.first_kept_entry_id,
        "compact: 保留从 firstKept 开始");
  check(session.entries().back().is("compaction"), "compact: entry 已落盘");
}

void test_recompaction_with_previous_summary() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "recompact.jsonl", pi::fs::to_utf8(dir.path));
  for (int i = 0; i < 6; ++i) {
    session.append_message(user_message("user message " + std::to_string(i)));
    session.append_message(assistant_message("assistant reply " + std::to_string(i)));
  }

  ScriptedProvider provider;
  provider.handler = [](const ChatRequest&) { return summary_result(); };

  CompactionSettings settings;
  settings.enabled = true;
  settings.context_window = 10000;
  settings.keep_recent_tokens = 8;

  const auto first = pi::context::compact_session(session, provider, settings, "", 500);
  check(first.compacted, "recompact: 首次压缩成功");

  const pi::session::Entry* kept_assistant = nullptr;
  for (const auto& entry : session.entries()) {
    if (entry.is_message() && entry.message().role() == "assistant") {
      kept_assistant = &entry;
    }
  }
  std::int64_t assistant_tokens = 0;
  if (kept_assistant != nullptr) {
    assistant_tokens = pi::context::estimate_message_tokens(kept_assistant->message().raw());
  }
  const Json tiny = user_message("x");
  const std::int64_t tiny_tokens = pi::context::estimate_message_tokens(tiny);
  session.append_message(tiny);

  // 让切点恰好落在上一份 compaction 之后的第一条 user 上：
  // tiny + 上一条 assistant 不足阈值，再加上该 user 后超过阈值。
  settings.keep_recent_tokens = tiny_tokens + assistant_tokens + 1;
  provider.requests.clear();

  const auto second = pi::context::compact_session(session, provider, settings, "", 600);
  check(second.compacted, "recompact: 仅有 previous summary 时仍可压缩");
  check(second.first_kept_entry_id == first.first_kept_entry_id,
        "recompact: 切点紧跟在上一份 compaction 之后");
  check(!second.summary.empty(), "recompact: 生成新摘要");
  check(provider.requests.size() == 1, "recompact: 一次摘要请求");
  if (!provider.requests.empty() && !provider.requests[0].messages.empty()) {
    const std::string prompt =
        provider.requests[0].messages.front()["content"][0].value("text", "");
    check(prompt.find("<previous-summary>") != std::string::npos,
          "recompact: 摘要请求包含 previous summary");
  }
  const auto path = session.context_path();
  check(!path.empty() && path.front()->is("compaction"), "recompact: 新 compaction 生效");
}

void test_compaction_file_lists() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "files.jsonl", pi::fs::to_utf8(dir.path));
  session.append_message(user_message("read and edit files"));
  session.append_message(Json{
      {"role", "assistant"},
      {"content", Json::array({Json{{"type", "toolCall"},
                                    {"id", "call_read"},
                                    {"name", "read"},
                                    {"arguments", Json{{"path", "src/a.cpp"}}}}})},
      {"stopReason", "toolUse"},
      {"timestamp", 1}});
  session.append_message(Json{
      {"role", "toolResult"},
      {"toolCallId", "call_read"},
      {"toolName", "read"},
      {"content", Json::array({Json{{"type", "text"}, {"text", "contents"}}})},
      {"timestamp", 1}});
  session.append_message(Json{
      {"role", "assistant"},
      {"content", Json::array({Json{{"type", "toolCall"},
                                    {"id", "call_edit"},
                                    {"name", "edit"},
                                    {"arguments", Json{{"path", "src/b.cpp"}}}}})},
      {"stopReason", "toolUse"},
      {"timestamp", 1}});
  session.append_message(Json{
      {"role", "toolResult"},
      {"toolCallId", "call_edit"},
      {"toolName", "edit"},
      {"content", Json::array({Json{{"type", "text"}, {"text", "ok"}}})},
      {"timestamp", 1}});
  session.append_message(assistant_message("done"));
  session.append_message(user_message("keep recent"));

  ScriptedProvider provider;
  provider.handler = [](const ChatRequest&) { return summary_result(); };
  CompactionSettings settings;
  settings.enabled = true;
  settings.context_window = 10000;
  settings.keep_recent_tokens = 1;

  const auto result = pi::context::compact_session(session, provider, settings, "", 500);
  check(result.compacted, "files: 压缩成功");
  check(result.read_files.size() == 1 && result.read_files[0] == "src/a.cpp",
        "files: 读取清单");
  check(result.modified_files.size() == 1 && result.modified_files[0] == "src/b.cpp",
        "files: 修改清单");
  check(!provider.requests.empty(), "files: 有摘要请求");
  if (!provider.requests.empty()) {
    const std::string prompt =
        provider.requests[0].messages.front()["content"][0].value("text", "");
    check(prompt.find("# Files Touched") != std::string::npos, "files: prompt 含文件清单");
    check(prompt.find("src/a.cpp") != std::string::npos, "files: prompt 含读取路径");
    check(prompt.find("src/b.cpp") != std::string::npos, "files: prompt 含修改路径");
  }
  const auto& entry = session.entries().back();
  check(entry.is("compaction") && entry.raw().contains("details"), "files: compaction details");
  if (entry.raw().contains("details")) {
    const auto& details = entry.raw()["details"];
    check(details["readFiles"].size() == 1 && details["readFiles"][0] == "src/a.cpp",
          "files: details 读取清单");
    check(details["modifiedFiles"].size() == 1 && details["modifiedFiles"][0] == "src/b.cpp",
          "files: details 修改清单");
  }
}

void test_compaction_event_will_retry() {
  AgentEvent failed;
  failed.kind = AgentEvent::Kind::CompactionEnd;
  failed.reason = "overflow";
  failed.error = "没有可摘要的消息";
  const Json failed_json = pi::agent::agent_event_to_json(failed);
  check(failed_json["willRetry"] == false, "event: 压缩失败时 willRetry=false");

  AgentEvent threshold;
  threshold.kind = AgentEvent::Kind::CompactionEnd;
  threshold.reason = "threshold";
  threshold.summary = "summary";
  check(pi::agent::agent_event_to_json(threshold)["willRetry"] == false, "event: threshold 不重试");

  AgentEvent recovered;
  recovered.kind = AgentEvent::Kind::CompactionEnd;
  recovered.reason = "overflow";
  recovered.summary = "summary";
  check(pi::agent::agent_event_to_json(recovered)["willRetry"] == true,
        "event: overflow 成功压缩后 willRetry=true");
}

void test_auto_compaction_and_projection() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "s.jsonl", pi::fs::to_utf8(dir.path));
  for (int i = 0; i < 8; ++i) {
    session.append_message(
        user_message("前文用户消息 " + std::to_string(i) + " " + std::string(80, 'x')));
    session.append_message(
        assistant_message("前文助手回复 " + std::to_string(i) + " " + std::string(80, 'y')));
  }

  ScriptedProvider provider;
  provider.handler = [](const ChatRequest& request) {
    if (is_summary_request(request)) {
      return summary_result();
    }
    ChatResult result;
    result.text = "done";
    result.stop_reason = "stop";
    result.usage.total_tokens = 10;
    return result;
  };

  AgentOptions options;
  options.cwd = dir.path;
  options.compaction.enabled = true;
  options.compaction.context_window = 200;
  options.compaction.reserve_tokens = 10;
  options.compaction.keep_recent_tokens = 20;

  pi::agent::ToolRegistry tools;
  AgentLoop loop(provider, session, tools, options);
  std::vector<AgentEvent> events;
  const auto result =
      loop.run("新的问题", [&](const AgentEvent& event) { events.push_back(event); });
  check(result.completed, "auto: 完成");

  bool compacted = false;
  for (const auto& event : events) {
    if (event.kind == AgentEvent::Kind::CompactionEnd && !event.error.empty() &&
        event.summary.empty()) {
      check(false, "auto: compaction 不应失败");
    }
    if (event.kind == AgentEvent::Kind::CompactionEnd && !event.summary.empty()) {
      compacted = true;
    }
  }
  check(compacted, "auto: 触发压缩");

  const auto& requests = provider.requests;
  check(requests.size() >= 2, "auto: 摘要 + 正式请求");
  if (!requests.empty()) {
    const auto& last = requests.back();
    check(!last.messages.empty() && last.messages.front().value("role", "") == "user",
          "auto: 首个消息是 user");
    const std::string text = last.messages.front()["content"][0].value("text", "");
    check(text.find("compacted into the following summary") != std::string::npos,
          "auto: 请求包含压缩摘要");
  }
}

void test_length_recovery() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "s.jsonl", pi::fs::to_utf8(dir.path));
  for (int i = 0; i < 4; ++i) {
    session.append_message(
        user_message("旧消息 " + std::to_string(i) + " " + std::string(60, 'a')));
    session.append_message(
        assistant_message("旧回复 " + std::to_string(i) + " " + std::string(60, 'b')));
  }

  ScriptedProvider provider;
  int normal_calls = 0;
  provider.handler = [&](const ChatRequest& request) {
    if (is_summary_request(request)) {
      return summary_result();
    }
    ++normal_calls;
    ChatResult result;
    if (normal_calls == 1) {
      result.text = "被截断";
      result.stop_reason = "length";
    } else {
      result.text = "恢复后完成";
      result.stop_reason = "stop";
    }
    result.usage.total_tokens = 10;
    return result;
  };

  AgentOptions options;
  options.cwd = dir.path;
  options.compaction.enabled = true;
  options.compaction.context_window = 5000;
  options.compaction.reserve_tokens = 100;
  options.compaction.keep_recent_tokens = 10;

  pi::agent::ToolRegistry tools;
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("触发 length", [](const AgentEvent&) {});
  check(result.completed, "length: 完成");
  check(normal_calls == 2, "length: 重试一次正式请求");
}

void test_overflow_recovery() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "s.jsonl", pi::fs::to_utf8(dir.path));
  for (int i = 0; i < 4; ++i) {
    session.append_message(
        user_message("旧消息 " + std::to_string(i) + " " + std::string(60, 'a')));
    session.append_message(
        assistant_message("旧回复 " + std::to_string(i) + " " + std::string(60, 'b')));
  }

  ScriptedProvider provider;
  int normal_calls = 0;
  provider.handler = [&](const ChatRequest& request) {
    if (is_summary_request(request)) {
      return summary_result();
    }
    ++normal_calls;
    if (normal_calls == 1) {
      throw std::runtime_error("HTTP 请求失败，状态码 400，响应: maximum context length exceeded");
    }
    ChatResult result;
    result.text = "恢复后完成";
    result.stop_reason = "stop";
    result.usage.total_tokens = 10;
    return result;
  };

  AgentOptions options;
  options.cwd = dir.path;
  options.compaction.enabled = true;
  options.compaction.context_window = 5000;
  options.compaction.reserve_tokens = 100;
  options.compaction.keep_recent_tokens = 10;

  pi::agent::ToolRegistry tools;
  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("触发溢出", [](const AgentEvent&) {});
  check(result.completed, "overflow: 完成");
  check(normal_calls == 2, "overflow: 压缩后重试");
}

void test_fallback_compaction_guard() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "fallback.jsonl", pi::fs::to_utf8(dir.path));
  session.append_message(user_message("single turn"));
  session.append_message(assistant_message(std::string(40000, 'x')));

  ScriptedProvider provider;
  provider.handler = [](const ChatRequest&) { return summary_result(); };

  CompactionSettings settings;
  settings.enabled = true;
  settings.context_window = 100000;
  // 比整段历史还大：cut 只能落到 assistant 兜底分支。
  settings.keep_recent_tokens = 1000000;

  std::int64_t total = 0;
  for (const auto* entry : session.context_path()) {
    total += pi::context::estimate_message_tokens(entry->message().raw());
  }

  const auto result =
      pi::context::compact_session(session, provider, settings, "", total + 100);
  check(!result.compacted, "fallback: 收益不足不压缩");
  check(provider.requests.empty(), "fallback: 不发摘要请求");
}

void test_summary_request_hooks_and_tokens_after() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "hooks.jsonl", pi::fs::to_utf8(dir.path));
  for (int i = 0; i < 8; ++i) {
    session.append_message(user_message("用户消息 " + std::to_string(i)));
    session.append_message(assistant_message("助手回复 " + std::to_string(i)));
  }

  ScriptedProvider provider;
  provider.handler = [](const ChatRequest& request) {
    if (is_summary_request(request)) {
      return summary_result();
    }
    return summary_result();
  };

  bool headers_called = false;
  bool context_called = false;
  bool before_called = false;
  AgentOptions options;
  options.provider = "test-provider";
  options.model = "test-model";
  options.system = std::string(70000, 's');
  options.compaction.enabled = true;
  options.compaction.context_window = 100000;
  options.compaction.reserve_tokens = 100;
  options.compaction.keep_recent_tokens = 20;
  options.before_provider_headers = [&](std::vector<std::string>& headers) {
    headers_called = true;
    headers.push_back("X-Summary: 1");
  };
  options.context_hook = [&](std::vector<Json>& messages) {
    context_called = true;
    (void)messages;
  };
  options.before_provider_request = [&](ChatRequest& request) {
    before_called = true;
    if (is_summary_request(request)) {
      request.max_tokens = 1234;
    }
  };

  pi::agent::ToolRegistry tools;
  AgentLoop loop(provider, session, tools, options);
  const auto outcome = loop.compact();

  check(outcome.compacted, "summary hooks: 压缩成功");
  check(headers_called && context_called && before_called, "summary hooks: 三个钩子均触发");
  check(!provider.requests.empty() && is_summary_request(provider.requests.front()),
        "summary hooks: 首个请求是摘要请求");
  if (!provider.requests.empty()) {
    const auto& request = provider.requests.front();
    check(request.provider == "test-provider" && request.model == "test-model",
          "summary hooks: provider/model 元数据");
    check(request.session_id == std::string{session.header().id},
          "summary hooks: session id 元数据");
    check(request.max_tokens == 1234, "summary hooks: before_request 可改写");
    bool found_header = false;
    for (const auto& header : request.extra_headers) {
      if (header == "X-Summary: 1") {
        found_header = true;
      }
    }
    check(found_header, "summary hooks: before_headers 可追加头");
  }
  // system prompt 约 2 万 token；旧实现只算摘要 + 保留消息，会明显偏小。
  check(outcome.tokens_after > 15000, "summary hooks: tokens_after 含 system/tools");
}

} // namespace

int main() {
  test_estimate();
  test_single_turn_split_compaction();
  test_compact_session();
  test_recompaction_with_previous_summary();
  test_compaction_file_lists();
  test_compaction_event_will_retry();
  test_auto_compaction_and_projection();
  test_length_recovery();
  test_overflow_recovery();
  test_fallback_compaction_guard();
  test_summary_request_hooks_and_tokens_after();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("compaction: all checks passed");
  return 0;
}
