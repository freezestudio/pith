#include "plugin/host.hpp"
#include "platform/process.hpp"
#include "base/fs.hpp"

#include "runtime/runtime.hpp"

#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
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
           ("pith-plugin-host-test-" + std::to_string(pi::platform::process_id()) + "-" +
            std::to_string(std::rand()));
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void write_file(const std::filesystem::path& path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void test_plugin_workspace_sandbox() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  const auto workspace = dir.path / "ws";
  std::filesystem::create_directories(workspace);
  const auto manifest = agent / "plugins" / "demo" / "pith-plugin.json";
  write_file(manifest, std::string{R"json({
    "name": "sandboxed",
    "version": "1.0.0",
    "apiVersion": 1,
    "command": ")json"} +
                           FAKE_PLUGIN_PATH + R"json(",
    "sandbox": "workspace",
    "tools": [
      {"name": "write_file", "description": "Write", "parameters": {"type": "object"}}
    ]
  })json");

  std::vector<std::string> warnings;
  auto manager =
      pi::plugin::Manager::start(agent, {}, false, {}, true, warnings, workspace);
  if (manager->tools().empty()) {
    // 当前环境无法应用 sandbox-exec/landlock（例如嵌套沙箱），跳过实机断言。
    std::printf("SKIP: plugin workspace sandbox 不可用\n");
    return;
  }

  pi::agent::Tool* tool = nullptr;
  for (const auto& candidate : manager->tools()) {
    if (candidate->name() == "write_file") {
      tool = candidate.get();
      break;
    }
  }
  check(tool != nullptr, "plugin sandbox: 找到 write_file 工具");
  if (tool == nullptr) {
    manager->stop();
    return;
  }

  pi::agent::ToolContext context;
  context.cwd = workspace;
  const auto outside = dir.path / "outside.txt";
  const auto denied = tool->execute(
      pi::agent::Json{{"path", pi::fs::to_utf8(outside)}, {"text", "x"}}, context);
  check(denied.is_error, "plugin sandbox: 工作区外写入被拒绝");
  check(!std::filesystem::exists(outside), "plugin sandbox: 外部文件未创建");

  const auto inside = workspace / "inside.txt";
  const auto allowed = tool->execute(
      pi::agent::Json{{"path", pi::fs::to_utf8(inside)}, {"text", "ok"}}, context);
  check(!allowed.is_error, "plugin sandbox: 工作区内写入成功");
  check(std::filesystem::exists(inside), "plugin sandbox: 内部文件已创建");
  manager->stop();
}

} // namespace

int main() {
  // 插件进程可能在握手前退出；测试进程与 pith 主程序一样忽略 SIGPIPE，
  // 让 write_line 返回 EPIPE 而不是终止宿主。
  pi::platform::ignore_broken_pipe();
  test_plugin_workspace_sandbox();
  TempDir dir;
  const auto manifest = dir.path / "plugins" / "demo" / "pith-plugin.json";
  write_file(manifest, std::string{R"json({
    "name": "demo",
    "version": "1.0.0",
    "apiVersion": 1,
    "command": ")json"} +
                           FAKE_PLUGIN_PATH + R"json(",
    "capabilities": ["tool", "event", "ui"],
    "events": ["tool_call", "session_before_*", "before_provider_request",
               "provider_stream_event", "session_shutdown", "context",
               "resources_discover", "model_select", "message_update",
               "thinking_level_select", "tool_execution_update"],
    "sandbox": "off",
    "commands": [
      {"name": "deploy", "description": "Deploy", "argumentHint": "[env]"}
    ],
    "keybindings": {"ctrl-g": "deploy"},
    "tools": [
      {"name": "echo", "description": "Echo", "parameters": {"type": "object"}},
      {"name": "last_event", "description": "Last event", "parameters": {"type": "object"}},
      {"name": "ask_ui", "description": "Ask UI", "parameters": {"type": "object"}}
    ]
  })json");

  std::vector<std::string> warnings;
  auto manager = pi::plugin::Manager::start(dir.path, {}, false, {}, true, warnings);
  check(warnings.empty(), "plugin host: 无 warning");
  check(manager->tools().size() == 3, "plugin host: 加载三个工具");
  check(manager->commands().size() == 1 && manager->commands()[0].name == "deploy",
        "plugin host: 插件命令");
  check(manager->has_command("deploy"), "plugin host: has_command");
  const auto command = manager->execute_command("deploy", "prod");
  check(command.found && command.result.value("prompt", "") == "plugin prompt: prod",
        "plugin host: 执行插件命令");
  check(manager->keybindings().size() == 1 &&
            manager->keybindings()[0].key == "ctrl-g",
        "plugin host: 快捷键声明");
  pi::agent::ToolContext context;
  const auto echo = manager->tools()[0]->execute(pi::agent::Json{{"text", "hi"}}, context);
  check(!echo.is_error && echo.text == "echo: hi", "plugin host: 工具调用");
  manager->notify("tool_call", pi::agent::Json{{"tool", "echo"}});
  const auto event = manager->tools()[1]->execute(pi::agent::Json::object(), context);
  check(!event.is_error && event.text.find("tool_call") != std::string::npos,
        "plugin host: 事件转发");
  manager->notify("session_shutdown", pi::agent::Json{{"session", "s.jsonl"}});
  const auto shutdown_event = manager->tools()[1]->execute(pi::agent::Json::object(), context);
  check(!shutdown_event.is_error &&
            shutdown_event.text.find("session_shutdown") != std::string::npos,
        "plugin host: session_shutdown 转发");
  check(manager->has_event_subscribers("tool_call") &&
            manager->has_event_subscribers("provider_stream_event"),
        "plugin host: 事件订阅过滤");
  manager->notify("agent_end", pi::agent::Json{{"reason", "stop"}});
  const auto filtered_event = manager->tools()[1]->execute(pi::agent::Json::object(), context);
  check(!filtered_event.is_error &&
            filtered_event.text.find("agent_end") == std::string::npos,
        "plugin host: 未订阅事件被过滤");

  manager->set_stream_budget(5, 1024 * 1024);
  for (int i = 0; i < 20; ++i) {
    manager->notify("provider_stream_event",
                    pi::agent::Json{{"data", pi::agent::Json{{"kind", "textDelta"}}}});
  }
  check(manager->dropped_events() >= 10, "plugin host: 流事件预算丢弃");
  manager->notify("tool_call", pi::agent::Json{{"tool", "after-throttle"}});
  const auto after_throttle = manager->tools()[1]->execute(pi::agent::Json::object(), context);
  check(!after_throttle.is_error &&
            after_throttle.text.find("after-throttle") != std::string::npos,
        "plugin host: 节流不影响普通事件");
  const auto blocked = manager->intercept_tool("blocked", pi::agent::Json::object());
  check(!blocked && blocked.error().message.find("blocked") != std::string::npos,
        "plugin host: 拦截拒绝");

  const auto allowed_session = manager->intercept_session_event(
      "session_before_switch", pi::agent::Json{{"path", "/tmp/ok.jsonl"}});
  check(allowed_session.allow, "plugin host: 会话事件默认放行");
  const auto blocked_session = manager->intercept_session_event(
      "session_before_switch", pi::agent::Json{{"path", "/tmp/blocked.jsonl"}});
  check(!blocked_session.allow &&
            blocked_session.reason.find("blocked") != std::string::npos,
        "plugin host: 会话事件取消");
  const auto rewritten_session =
      manager->intercept_session_event("session_before_new", pi::agent::Json::object());
  check(rewritten_session.allow &&
            rewritten_session.payload.value("seed", "") == "from-plugin",
        "plugin host: 会话事件载荷改写");

  const auto provider_payload = manager->intercept_provider_request(
      pi::agent::Json{{"system", "REWRITE me"}, {"model", "m"}});
  check(provider_payload.value("system", "") == "rewritten by fake plugin",
        "plugin host: provider 请求改写");
  check(provider_payload.value("model", "") == "m",
        "plugin host: provider 请求保留其他字段");
  const auto untouched = manager->intercept_provider_request(
      pi::agent::Json{{"system", "keep"}});
  check(untouched.value("system", "") == "keep", "plugin host: provider 请求默认不改");

  const pi::Json messages = pi::Json::array({
      pi::Json{{"role", "user"}, {"content", "keep"}},
      pi::Json{{"role", "drop"}, {"content", "remove me"}},
      pi::Json{{"role", "assistant"}, {"content", "kept"}},
  });
  const pi::Json filtered = manager->intercept_context(messages);
  check(filtered.is_array() && filtered.size() == 2, "plugin host: context 过滤消息");
  const pi::Json unchanged_context =
      manager->intercept_context(pi::Json::array({pi::Json{{"role", "user"}}}));
  check(unchanged_context.size() == 1, "plugin host: context 默认不改");

  write_file(dir.path / "resources" / "skills" / "demo" / "SKILL.md", "# demo skill\n");
  write_file(dir.path / "resources" / "prompts" / "demo.md", "demo prompt\n");
  write_file(dir.path / "resources" / "themes" / "demo.json", "{}\n");
  const pi::Json discovered = manager->discover_resources(
      pi::agent::Json{{"cwd", pi::fs::to_utf8(dir.path)}, {"reason", "startup"}});
  check(discovered["skillPaths"].size() == 1 &&
            discovered["skillPaths"][0].get<std::string>().find("/skills") != std::string::npos,
        "plugin host: resources_discover skill 路径");
  check(discovered["promptPaths"].size() == 1, "plugin host: resources_discover prompt 路径");
  check(discovered["themePaths"].size() == 1, "plugin host: resources_discover theme 路径");

  manager->notify("model_select",
                  pi::agent::Json{{"model", pi::agent::Json{{"id", "m"}}},
                                  {"source", "cycle"}});
  const auto model_event = manager->tools()[1]->execute(pi::agent::Json::object(), context);
  check(!model_event.is_error && model_event.text.find("model_select") != std::string::npos &&
            model_event.text.find("cycle") != std::string::npos,
        "plugin host: model_select 事件");

  manager->notify("message_update",
                  pi::agent::Json{{"assistantMessageEvent",
                                   pi::agent::Json{{"type", "text_delta"}, {"delta", "hi"}}},
                                  {"channel", "text"}});
  const auto update_event = manager->tools()[1]->execute(pi::agent::Json::object(), context);
  check(!update_event.is_error &&
            update_event.text.find("message_update") != std::string::npos &&
            update_event.text.find("text_delta") != std::string::npos,
        "plugin host: message_update 事件");

  manager->notify("thinking_level_select",
                  pi::agent::Json{{"level", "high"}, {"previousLevel", "medium"}});
  const auto thinking_event = manager->tools()[1]->execute(pi::agent::Json::object(), context);
  check(!thinking_event.is_error &&
            thinking_event.text.find("thinking_level_select") != std::string::npos &&
            thinking_event.text.find("previousLevel") != std::string::npos,
        "plugin host: thinking_level_select 事件");

  manager->notify("tool_execution_update",
                  pi::agent::Json{{"toolCallId", "c1"}, {"partialResult", "chunk"}});
  const auto tool_update_event =
      manager->tools()[1]->execute(pi::agent::Json::object(), context);
  check(!tool_update_event.is_error &&
            tool_update_event.text.find("partialResult") != std::string::npos,
        "plugin host: tool_execution_update partialResult");

  int observed_hooks = 0;
  manager->set_hook_observer(
      [&](const pi::plugin::PluginHookRecord&) { ++observed_hooks; });
  (void)manager->intercept_tool("blocked", pi::agent::Json::object());
  (void)manager->intercept_tool("echo", pi::agent::Json{{"text", "rewrite"}});
  (void)manager->intercept_provider_request(pi::agent::Json{{"system", "REWRITE"}});
  const auto hooks = manager->recent_hooks();
  bool saw_deny = false;
  bool saw_tool_rewrite = false;
  bool saw_provider_rewrite = false;
  for (const auto& hook : hooks) {
    if (hook.hook == "tool_call" && hook.action == "deny" && hook.plugin == "demo") {
      saw_deny = true;
    }
    if (hook.hook == "tool_call" && hook.action == "rewrite" && hook.fields.size() == 1 &&
        hook.fields[0] == "arguments") {
      saw_tool_rewrite = true;
    }
    if (hook.hook == "before_provider_request" && hook.action == "rewrite" &&
        !hook.fields.empty()) {
      saw_provider_rewrite = true;
    }
  }
  check(observed_hooks >= 3, "plugin host: 诊断观察者回调");
  check(saw_deny, "plugin host: 诊断记录拒绝");
  check(saw_tool_rewrite, "plugin host: 诊断记录参数改写");
  check(saw_provider_rewrite, "plugin host: 诊断记录请求改写");
  const auto rewritten =
      manager->intercept_tool("echo", pi::agent::Json{{"text", "rewrite"}});
  check(rewritten && rewritten->value("text", "") == "rewritten",
        "plugin host: 参数改写");

  manager->set_ui_handler([](const pi::Json& request) {
    check(request.value("kind", "") == "input", "plugin host: ui 请求参数");
    return pi::Result<pi::Json>{pi::Json{{"value", "yes"}}};
  });
  const auto ui = manager->tools()[2]->execute(pi::agent::Json::object(), context);
  check(!ui.is_error && ui.text == "ui: yes", "plugin host: ui 请求");
  manager->stop();
  manager.reset();

  auto disabled = pi::plugin::Manager::start(dir.path, {}, false, {}, false, warnings);
  check(disabled->tools().empty(), "plugin host: 禁用");
  disabled->stop();

  // Runtime 析构应发送 session_shutdown。
  {
    const auto log = dir.path / "lifecycle.log";
    pi::platform::set_env("PITH_FAKE_EVENT_LOG", pi::fs::to_utf8(log).c_str());
    {
      pi::runtime::Runtime runtime;
      runtime.cwd = dir.path;
      runtime.session_path = dir.path / "s.jsonl";
      std::vector<std::string> runtime_warnings;
      // cwd 作为 workspace 沙箱根，允许插件写 lifecycle.log。
      runtime.plugins =
          pi::plugin::Manager::start(dir.path, {}, false, {}, true, runtime_warnings, dir.path);
      check(runtime.plugins != nullptr && !runtime.plugins->tools().empty(),
            "plugin host: runtime 加载插件");
    }
    pi::platform::unset_env("PITH_FAKE_EVENT_LOG");
    std::ifstream in(log);
    const std::string events{std::istreambuf_iterator<char>(in),
                             std::istreambuf_iterator<char>()};
    check(events.find("session_shutdown") != std::string::npos,
          "plugin host: runtime 发送 session_shutdown");
  }

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("plugin_host: all checks passed");
  return 0;
}
