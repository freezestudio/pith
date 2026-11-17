#include "plugin/host.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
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
           ("pith-plugin-host-test-" + std::to_string(std::rand()));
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

} // namespace

int main() {
  TempDir dir;
  const auto manifest = dir.path / "plugins" / "demo" / "pith-plugin.json";
  write_file(manifest, std::string{R"json({
    "name": "demo",
    "version": "1.0.0",
    "apiVersion": 1,
    "command": ")json"} +
                           FAKE_PLUGIN_PATH + R"json(",
    "capabilities": ["tool", "event", "ui"],
    "sandbox": "workspace",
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
  pi::agent::ToolContext context;
  const auto echo = manager->tools()[0]->execute(pi::agent::Json{{"text", "hi"}}, context);
  check(!echo.is_error && echo.text == "echo: hi", "plugin host: 工具调用");
  manager->notify("tool_call", pi::agent::Json{{"tool", "echo"}});
  const auto event = manager->tools()[1]->execute(pi::agent::Json::object(), context);
  check(!event.is_error && event.text.find("tool_call") != std::string::npos,
        "plugin host: 事件转发");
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

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("plugin_host: all checks passed");
  return 0;
}
