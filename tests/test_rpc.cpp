#include "agent/loop.hpp"
#include "base/fs.hpp"
#include "tool_api/tool.hpp"
#include "rpc/server.hpp"
#include "session/store.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <sstream>
#include <streambuf>
#include <string>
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

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-rpc-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

using pi::agent::Json;

// 永远等待取消：让测试可以确定性地走 abort → agent_settled 路径。
class BlockingProvider final : public pi::provider::Provider {
public:
  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }

  pi::provider::ChatResult chat(const pi::provider::ChatRequest&,
                                const pi::provider::EventCallback& on_event,
                                const std::atomic_bool* cancel) override {
    if (on_event) {
      pi::provider::StreamEvent event;
      event.kind = pi::provider::StreamEvent::Kind::TextDelta;
      event.text = "thinking...";
      on_event(event);
    }
    while (cancel != nullptr && !cancel->load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    pi::provider::ChatResult result;
    result.text = "partial";
    result.stop_reason = "aborted";
    return result;
  }
};

std::vector<Json> parse_records(const std::string& text) {
  std::vector<Json> records;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) {
      continue;
    }
    try {
      records.push_back(Json::parse(line));
    } catch (const std::exception&) {
      check(false, "rpc: 输出必须是合法 JSONL");
    }
  }
  return records;
}

const Json* find_response(const std::vector<Json>& records, const std::string& id) {
  for (const auto& record : records) {
    if (record.value("type", "") == "response" && record.value("id", "") == id) {
      return &record;
    }
  }
  return nullptr;
}

const Json* find_event(const std::vector<Json>& records, const std::string& type) {
  for (const auto& record : records) {
    if (record.value("type", "") == type) {
      return &record;
    }
  }
  return nullptr;
}

void test_rpc_protocol() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "rpc.jsonl", pi::fs::to_utf8(dir.path));

  BlockingProvider provider;
  pi::agent::ToolRegistry tools;
  pi::agent::AgentOptions options;
  options.cwd = dir.path;
  options.thinking = false;
  pi::agent::AgentLoop loop(provider, session, tools, options);

  pi::rpc::Meta meta;
  meta.cwd = pi::fs::to_utf8(dir.path);
  meta.session_file = pi::fs::to_utf8((dir.path / "rpc.jsonl"));
  meta.session_id = session.header().id;
  meta.provider = "fake";
  meta.model = "fake-model";
  meta.base_url = "http://127.0.0.1";
  meta.api = "openai-completions";
  meta.thinking_level = "off";
  meta.reasoning = true;
  meta.diagnostics.push_back(pi::provider::model_diagnostic_json(
      pi::provider::ModelDiagnostic{"warning", "models.json", "/tmp/models.json",
                                    "contextWindow 应为数字"}));

  const std::string original_session_id = session.header().id;

  std::istringstream input(
      R"({"id":"s1","type":"get_state"})"
      "\n"
      R"({"id":"m1","type":"get_messages"})"
      "\n"
      R"({"id":"l1","type":"get_last_assistant_text"})"
      "\n"
      R"({"id":"q1","type":"steer","message":"change direction"})"
      "\n"
      R"({"id":"c1","type":"clear_queue"})"
      "\n"
      R"({"id":"ac1","type":"set_auto_compaction","enabled":false})"
      "\n"
      R"({"id":"ac2","type":"set_auto_compaction","enabled":true})"
      "\n"
      R"({"id":"sn","type":"set_session_name","name":"demo session"})"
      "\n"
      R"({"id":"sn2","type":"set_session_name","name":""})"
      "\n"
      R"({"id":"s4","type":"get_state"})"
      "\n"
      R"({"id":"p1","type":"prompt","message":"hello"})"
      "\n"
      R"({"id":"p2","type":"prompt","message":"queued steer","streamingBehavior":"steer"})"
      "\n"
      R"({"id":"sb","type":"get_state"})"
      "\n"
      R"({"id":"a1","type":"abort"})"
      "\n"
      R"({"id":"s2","type":"get_state"})"
      "\n"
      R"({"id":"ge","type":"get_entries"})"
      "\n"
      R"({"id":"gt","type":"get_tree"})"
      "\n"
      R"({"id":"sm","type":"set_model","provider":"fake","modelId":"fake-model-2"})"
      "\n"
      R"({"id":"gm","type":"get_available_models"})"
      "\n"
      R"({"id":"cm","type":"cycle_model"})"
      "\n"
      R"({"id":"tl","type":"get_available_thinking_levels"})"
      "\n"
      R"({"id":"st","type":"set_thinking_level","level":"high"})"
      "\n"
      R"({"id":"ct","type":"cycle_thinking_level"})"
      "\n"
      R"({"id":"ar1","type":"set_auto_retry","enabled":false})"
      "\n"
      R"({"id":"ar2","type":"abort_retry"})"
      "\n"
      R"({"id":"smode","type":"set_steering_mode","mode":"one-at-a-time"})"
      "\n"
      R"({"id":"fmode","type":"set_follow_up_mode","mode":"all"})"
      "\n"
      R"({"id":"gc","type":"get_commands"})"
      "\n"
      R"({"id":"b1","type":"bash","command":"echo BASH"})"
      "\n"
      R"({"id":"ab","type":"abort_bash"})"
      "\n"
      R"({"id":"ex","type":"export_html","outputPath":"out.html"})"
      "\n"
      R"({"id":"fm","type":"get_fork_messages"})"
      "\n"
      R"({"id":"cp","type":"compact"})"
      "\n"
      R"({"id":"pl","type":"get_plugins"})"
      "\n"
      R"({"id":"ns","type":"new_session"})"
      "\n"
      R"({"id":"cl","type":"clone"})"
      "\n"
      R"({"id":"fk","type":"fork"})"
      "\n"
      R"({"id":"x1","type":"bogus"})"
      "\n"
      "not json\n");
  std::ostringstream output;

  pi::rpc::ModelControl control;
  control.switch_model = [](const std::string& pattern, const std::string& provider,
                            pi::agent::AgentOptions&, pi::provider::ModelInfo& selected,
                            std::string&) {
    selected.id = pattern;
    selected.provider = provider;
    selected.api = "openai-completions";
    selected.context_window = 1234;
    return true;
  };
  control.list_models = [] {
    pi::provider::ModelInfo model;
    model.id = "fake-model";
    model.provider = "fake";
    return std::vector<pi::provider::ModelInfo>{model};
  };
  control.cycle_model = [](int, pi::agent::AgentOptions&, pi::provider::ModelInfo& selected,
                           std::string&) {
    selected.id = "fake-model-cycle";
    selected.provider = "fake";
    selected.api = "openai-completions";
    selected.reasoning = true;
    return true;
  };

  pi::rpc::BashControl bash_control;
  bash_control.run = [](const std::string& command, const std::atomic_bool*) {
    return pi::agent::ToolResult{"bash: " + command, false, pi::agent::Json{{"exitCode", 0}}};
  };

  pi::rpc::SessionControl session_control;
  session_control.seed_new = [](pi::session::Session&) {};
  session_control.intercept =
      [](std::string_view event, const pi::agent::Json& payload,
         std::string& error) -> std::optional<pi::agent::Json> {
    if (event == "session_before_compact") {
      error = "blocked by test plugin";
      return std::nullopt;
    }
    return std::optional<pi::agent::Json>{payload};
  };

  pi::context::Resources resources;
  resources.templates.push_back(
      pi::context::PromptTemplate{"tpl", "template desc", "", "body", dir.path / "tpl.md"});
  resources.skills.push_back(pi::context::Skill{"sk", "skill desc", dir.path / "SKILL.md"});

  pi::rpc::PluginControl plugin_control;
  plugin_control.snapshot = [] {
    return pi::agent::Json{{"plugins", pi::agent::Json::array()},
                           {"hooks", pi::agent::Json::array()},
                           {"droppedEvents", 3}};
  };
  pi::rpc::Server server(loop, session, std::move(resources), std::move(control),
                         std::move(bash_control), std::move(session_control),
                         std::move(plugin_control), std::move(meta), input, output);
  server.notify_plugin_hook(
      pi::agent::Json{{"hook", "tool_call"}, {"plugin", "demo"}, {"action", "rewrite"}});
  const int code = server.serve();
  check(code == 0, "rpc: serve 正常退出");

  const auto records = parse_records(output.str());

  const Json* state = find_response(records, "s1");
  check(state != nullptr, "rpc: get_state 有响应");
  if (state != nullptr) {
    check((*state).value("success", false), "rpc: get_state 成功");
    const auto& data = (*state)["data"];
    check(data.value("sessionId", "") == original_session_id, "rpc: sessionId");
    check(data.value("sessionName", "x").empty(), "rpc: 初始 sessionName 为空");
    check(!data.value("isStreaming", true), "rpc: 初始未运行");
    check(data.value("messageCount", -1) == 0, "rpc: 初始消息数为 0");
    check(data["model"].value("id", "") == "fake-model", "rpc: model 对象");
    check(data["diagnostics"].is_array() && data["diagnostics"].size() == 1,
          "rpc: diagnostics 数组");
    check(data["diagnostics"][0].value("source", "") == "models.json",
          "rpc: diagnostics source");
    check(data["diagnostics"][0].value("path", "") == "/tmp/models.json",
          "rpc: diagnostics path");
  }

  const Json* messages = find_response(records, "m1");
  check(messages != nullptr && (*messages)["data"]["messages"].empty(), "rpc: 初始消息为空");

  const Json* last = find_response(records, "l1");
  check(last != nullptr && (*last)["data"]["text"].is_null(), "rpc: 无助手文本返回 null");

  const Json* steer = find_response(records, "q1");
  check(steer != nullptr && (*steer)["data"].value("disposition", "") == "queued",
        "rpc: steer 入队");

  const Json* cleared = find_response(records, "c1");
  check(cleared != nullptr, "rpc: clear_queue 有响应");
  if (cleared != nullptr) {
    const auto& data = (*cleared)["data"];
    check(data["steering"].size() == 1 && data["steering"][0] == "change direction",
          "rpc: clear_queue 返回 steering");
    check(data["followUp"].empty(), "rpc: clear_queue 返回 followUp");
  }

  const Json* auto_off = find_response(records, "ac1");
  check(auto_off != nullptr && (*auto_off).value("success", false), "rpc: 关闭自动压缩");
  const Json* auto_on = find_response(records, "ac2");
  check(auto_on != nullptr && (*auto_on).value("success", false), "rpc: 开启自动压缩");

  const Json* name_set = find_response(records, "sn");
  check(name_set != nullptr && (*name_set).value("success", false), "rpc: set_session_name");
  const Json* name_empty = find_response(records, "sn2");
  check(name_empty != nullptr && !(*name_empty).value("success", true),
        "rpc: 空 session name 拒绝");
  const Json* named_state = find_response(records, "s4");
  check(named_state != nullptr && (*named_state)["data"].value("sessionName", "") == "demo session",
        "rpc: get_state sessionName");

  const Json* prompt = find_response(records, "p1");
  check(prompt != nullptr && (*prompt)["data"].value("disposition", "") == "started",
        "rpc: prompt 启动");

  const Json* queued = find_response(records, "p2");
  check(queued != nullptr && (*queued)["data"].value("disposition", "") == "queued",
        "rpc: 运行中 prompt 可 steer 入队");

  const Json* busy_state = find_response(records, "sb");
  check(busy_state != nullptr && (*busy_state).value("success", false), "rpc: 运行中 get_state");
  check(busy_state != nullptr && (*busy_state)["data"].value("isStreaming", false),
        "rpc: 运行中 isStreaming");

  const Json* abort = find_response(records, "a1");
  check(abort != nullptr && (*abort).value("success", false), "rpc: abort 成功");

  const Json* after = find_response(records, "s2");
  check(after != nullptr && !(*after)["data"].value("isStreaming", true), "rpc: abort 后空闲");
  check(after != nullptr && (*after)["data"].value("messageCount", 0) >= 1,
        "rpc: abort 后消息已落盘");

  check(find_event(records, "agent_start") != nullptr, "rpc: 事件 agent_start");
  const Json* settled = find_event(records, "agent_settled");
  check(settled != nullptr && settled->value("aborted", false), "rpc: agent_settled aborted");

  const Json* entries = find_response(records, "ge");
  check(entries != nullptr && !(*entries)["data"]["entries"].empty(), "rpc: get_entries");
  check(entries != nullptr && (*entries)["data"]["leafId"].is_string(), "rpc: get_entries leaf");
  const Json* tree = find_response(records, "gt");
  check(tree != nullptr && !(*tree)["data"]["tree"].empty(), "rpc: get_tree");

  const Json* switched = find_response(records, "sm");
  check(switched != nullptr && (*switched).value("success", false), "rpc: set_model 成功");
  if (switched != nullptr) {
    check((*switched)["data"].value("id", "") == "fake-model-2", "rpc: set_model 返回模型");
  }
  const Json* available = find_response(records, "gm");
  check(available != nullptr && (*available)["data"]["models"].size() == 1,
        "rpc: get_available_models");

  const Json* cycled = find_response(records, "cm");
  check(cycled != nullptr && (*cycled).value("success", false), "rpc: cycle_model 成功");
  if (cycled != nullptr) {
    check((*cycled)["data"].value("id", "") == "fake-model-cycle", "rpc: cycle_model 返回模型");
  }
  const Json* levels = find_response(records, "tl");
  check(levels != nullptr && (*levels)["data"]["levels"].size() == 5,
        "rpc: get_available_thinking_levels");
  const Json* set_level = find_response(records, "st");
  check(set_level != nullptr && (*set_level).value("success", false), "rpc: set_thinking_level");
  if (set_level != nullptr) {
    check((*set_level)["data"].value("level", "") == "high", "rpc: set_thinking_level 返回");
  }
  const Json* cycle_level = find_response(records, "ct");
  check(cycle_level != nullptr && (*cycle_level).value("success", false),
        "rpc: cycle_thinking_level");
  if (cycle_level != nullptr) {
    check((*cycle_level)["data"].value("level", "") == "off", "rpc: cycle_thinking_level 回绕");
  }
  const Json* auto_retry = find_response(records, "ar1");
  check(auto_retry != nullptr && (*auto_retry).value("success", false), "rpc: set_auto_retry");
  if (auto_retry != nullptr) {
    check(!(*auto_retry)["data"].value("enabled", true), "rpc: set_auto_retry 返回");
  }
  check(find_response(records, "ar2") != nullptr &&
            (*find_response(records, "ar2")).value("success", false),
        "rpc: abort_retry");
  check(find_response(records, "smode") != nullptr &&
            (*find_response(records, "smode")).value("success", false),
        "rpc: set_steering_mode");
  check(find_response(records, "fmode") != nullptr &&
            (*find_response(records, "fmode")).value("success", false),
        "rpc: set_follow_up_mode");
  const Json* commands = find_response(records, "gc");
  check(commands != nullptr && (*commands)["data"]["commands"].size() == 2, "rpc: get_commands");

  const Json* bash = find_response(records, "b1");
  check(bash != nullptr && (*bash).value("success", false), "rpc: bash 成功");
  if (bash != nullptr) {
    check((*bash)["data"].value("output", "").find("BASH") != std::string::npos, "rpc: bash 输出");
    check((*bash)["data"].value("exitCode", -1) == 0, "rpc: bash exitCode");
  }
  const Json* abort_bash = find_response(records, "ab");
  check(abort_bash != nullptr && (*abort_bash).value("success", false), "rpc: abort_bash");

  const Json* exported = find_response(records, "ex");
  check(exported != nullptr && (*exported).value("success", false), "rpc: export_html 成功");
  if (exported != nullptr) {
    const auto path = std::filesystem::path{(*exported)["data"].value("path", "")};
    check(std::filesystem::is_regular_file(path), "rpc: export_html 文件存在");
    std::ifstream in(path);
    std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    check(content.find("pith session") != std::string::npos, "rpc: export_html 内容");
  }

  const Json* fork_messages = find_response(records, "fm");
  check(fork_messages != nullptr && (*fork_messages).value("success", false),
        "rpc: get_fork_messages");
  check(fork_messages != nullptr && !(*fork_messages)["data"]["messages"].empty(),
        "rpc: get_fork_messages 返回用户消息");
  bool plugin_hook_notice = false;
  for (const auto& record : records) {
    if (record.value("type", "") == "plugin_hook" &&
        record["payload"].value("plugin", "") == "demo") {
      plugin_hook_notice = true;
    }
  }
  check(plugin_hook_notice, "rpc: plugin_hook 通知");

  const Json* plugins = find_response(records, "pl");
  check(plugins != nullptr && (*plugins).value("success", false) &&
            (*plugins)["data"].value("droppedEvents", 0) == 3,
        "rpc: get_plugins");

  const Json* compact_blocked = find_response(records, "cp");
  check(compact_blocked != nullptr && !(*compact_blocked).value("success", true) &&
            (*compact_blocked).value("error", "").find("blocked by test plugin") !=
                std::string::npos,
        "rpc: 插件取消 compact");

  const Json* new_session = find_response(records, "ns");
  check(new_session != nullptr && (*new_session).value("success", false), "rpc: new_session");
  if (new_session != nullptr && !(*new_session).value("success", true)) {
    std::fprintf(stderr, "  new_session error: %s\n", (*new_session).value("error", "").c_str());
  }
  const Json* clone = find_response(records, "cl");
  check(clone != nullptr && (*clone).value("success", false), "rpc: clone");
  if (clone != nullptr && !(*clone).value("success", true)) {
    std::fprintf(stderr, "  clone error: %s\n", (*clone).value("error", "").c_str());
  }
  const Json* fork = find_response(records, "fk");
  check(fork != nullptr && (*fork).value("success", false), "rpc: fork");
  if (fork != nullptr && !(*fork).value("success", true)) {
    std::fprintf(stderr, "  fork error: %s\n", (*fork).value("error", "").c_str());
  }

  const Json* unsupported = find_response(records, "x1");
  check(unsupported != nullptr && !(*unsupported).value("success", true),
        "rpc: 未实现命令返回失败");
  if (unsupported != nullptr) {
    check(unsupported->value("error", "").find("Unsupported command") != std::string::npos,
          "rpc: 未实现命令文案");
  }

  bool parse_error = false;
  for (const auto& record : records) {
    if (record.value("type", "") == "response" && record.value("command", "") == "parse" &&
        !record.value("success", true)) {
      parse_error = true;
    }
  }
  check(parse_error, "rpc: 非法 JSON 返回 parse 错误");
}

class BlockingInputBuffer final : public std::streambuf {
public:
  void write(std::string_view text) {
    std::lock_guard lock(mutex_);
    for (char c : text) {
      data_.push_back(c);
    }
    cv_.notify_all();
  }
  void close() {
    std::lock_guard lock(mutex_);
    closed_ = true;
    cv_.notify_all();
  }

protected:
  int_type underflow() override {
    std::unique_lock lock(mutex_);
    cv_.wait(lock, [&] { return !data_.empty() || closed_; });
    if (data_.empty()) {
      return traits_type::eof();
    }
    return traits_type::to_int_type(data_.front());
  }
  int_type uflow() override {
    std::unique_lock lock(mutex_);
    cv_.wait(lock, [&] { return !data_.empty() || closed_; });
    if (data_.empty()) {
      return traits_type::eof();
    }
    const char c = data_.front();
    data_.pop_front();
    return traits_type::to_int_type(c);
  }

private:
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<char> data_;
  bool closed_ = false;
};

void test_system_message_not_counted() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "system.jsonl", "/tmp");
  session.append_message(Json{{"role", "system"}, {"content", "system prompt"}});

  BlockingProvider provider;
  pi::agent::ToolRegistry tools;
  pi::agent::AgentOptions options;
  options.cwd = dir.path;
  pi::agent::AgentLoop loop(provider, session, tools, options);

  pi::rpc::Meta meta;
  meta.cwd = pi::fs::to_utf8(dir.path);
  meta.session_file = pi::fs::to_utf8(session.path());
  meta.session_id = session.header().id;
  meta.provider = "fake";
  meta.model = "fake-model";
  meta.api = "openai-completions";

  std::istringstream input(
      R"({"id":"s","type":"get_state"})"
      "\n"
      R"({"id":"m","type":"get_messages"})"
      "\n"
      R"({"id":"e","type":"get_entries"})"
      "\n");
  std::ostringstream output;
  pi::rpc::Server server(loop, session, pi::context::Resources{}, pi::rpc::ModelControl{},
                         pi::rpc::BashControl{}, pi::rpc::SessionControl{},
                         pi::rpc::PluginControl{}, std::move(meta), input, output);
  check(server.serve() == 0, "rpc system: serve");

  const auto records = parse_records(output.str());
  const Json* state = find_response(records, "s");
  check(state != nullptr && (*state)["data"].value("messageCount", -1) == 0,
        "rpc system: messageCount 不含 system");
  const Json* messages = find_response(records, "m");
  check(messages != nullptr && (*messages)["data"]["messages"].empty(),
        "rpc system: get_messages 不含 system");
  const Json* entries = find_response(records, "e");
  check(entries != nullptr && !(*entries)["data"]["entries"].empty(),
        "rpc system: get_entries 仍保留 system");
}

void test_extension_ui_bridge() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "ui.jsonl", "/tmp");
  BlockingProvider provider;
  pi::agent::ToolRegistry tools;
  pi::agent::AgentOptions options;
  pi::agent::AgentLoop loop(provider, session, tools, options);

  pi::rpc::Meta meta;
  meta.cwd = pi::fs::to_utf8(dir.path);
  meta.session_file = pi::fs::to_utf8(session.path());
  meta.session_id = session.header().id;
  meta.provider = "fake";
  meta.model = "fake";
  meta.api = "openai-completions";

  BlockingInputBuffer buffer;
  std::istream input(&buffer);
  std::ostringstream output;
  pi::rpc::Server server(loop, session, pi::context::Resources{}, pi::rpc::ModelControl{},
                         pi::rpc::BashControl{}, pi::rpc::SessionControl{},
                         pi::rpc::PluginControl{}, std::move(meta), input, output);
  std::thread serve_thread([&] { server.serve(); });
  std::thread writer([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    buffer.write(
        R"({"id":"u1","type":"extension_ui_response","requestId":"ui-1","value":"yes"})"
        "\n");
  });

  const auto result = server.handle_ui_request(
      Json{{"kind", "input"}, {"title", "plugin input"}});
  check(result && *result == "yes", "rpc: extension_ui 请求/响应");
  writer.join();
  buffer.close();
  serve_thread.join();
}

} // namespace

int main() {
  test_rpc_protocol();
  test_system_message_not_counted();
  test_extension_ui_bridge();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("rpc: all checks passed");
  return 0;
}
