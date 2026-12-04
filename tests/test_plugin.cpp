#include "pith/plugin/plugin_v1.h"
#include "platform/process.hpp"
#include "plugin/manifest.hpp"
#include "plugin/status.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>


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
           ("pith-plugin-test-" + std::to_string(pi::platform::process_id()) + "-" +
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

} // namespace

int main() {
  static_assert(PITH_PLUGIN_API_VERSION == 1, "ABI v1");
  check(std::string{PITH_PLUGIN_ENTRY_SYMBOL} == "pith_plugin_entry_v1", "plugin: entry symbol");

  TempDir dir;
  const auto manifest_path = dir.path / "plugins" / "demo" / "pith-plugin.json";
  write_file(manifest_path, R"json({
    "name": "demo",
    "version": "1.0.0",
    "apiVersion": 1,
    "sandbox": "workspace",
    "command": "demo-plugin",
    "args": ["--stdio"],
    "readPaths": ["libs", "C:/pith-abs-libs"],
    "capabilities": ["tool", "event"],
    "events": ["tool_*", "provider_stream_event"],
    "tools": [
      {"name": "demo_echo", "description": "Echo", "parameters": {"type": "object"}}
    ]
  })json");

  const auto hook_json = pi::plugin::hook_record_json(
      pi::plugin::PluginHookRecord{"tool_call", "demo", "rewrite", {"arguments"}, "echo", 4200});
  check(hook_json.value("hook", "") == "tool_call" &&
            hook_json.value("plugin", "") == "demo" &&
            hook_json["fields"].size() == 1 && hook_json.value("durationUs", 0) == 4200,
        "plugin: hook JSON");

  check(pi::plugin::event_matches("*", "anything"), "plugin: 通配 *");
  check(pi::plugin::event_matches("tool_*", "tool_call"), "plugin: 通配前缀");
  check(!pi::plugin::event_matches("tool_*", "session_start"), "plugin: 通配不匹配");
  check(pi::plugin::event_matches("session_before_*", "session_before_switch"),
        "plugin: 通配 session_before");

  const auto manifest = pi::plugin::load_manifest(manifest_path);
  check(manifest.has_value(), "plugin: 清单解析");
  if (manifest) {
    check(manifest->name == "demo" && manifest->args.size() == 1, "plugin: 字段");
    check(manifest->tools.size() == 1 && manifest->tools[0].name == "demo_echo", "plugin: 工具");
    check(manifest->capabilities.size() == 2, "plugin: capabilities");
    check(manifest->sandbox == "workspace", "plugin: sandbox");
    check(manifest->events.size() == 2, "plugin: events 解析");
    check(pi::plugin::wants_event(*manifest, "tool_call"), "plugin: events 通配匹配");
    check(pi::plugin::wants_event(*manifest, "provider_stream_event"),
          "plugin: events 精确匹配");
    check(!pi::plugin::wants_event(*manifest, "session_start"), "plugin: events 过滤");
  }

  write_file(dir.path / "plugins" / "bad" / "pith-plugin.json", R"json({"name":""})json");
  const auto discovery = pi::plugin::discover_plugins(dir.path, {}, false, {}, true);
  check(discovery.plugins.size() == 1, "plugin: 发现有效插件");
  check(discovery.warnings.size() == 1, "plugin: 无效清单产生 warning");

  write_file(dir.path / "broken.json", "{");
  check(!pi::plugin::load_manifest(dir.path / "broken.json").has_value(), "plugin: 非法 JSON");

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("plugin: all checks passed");
  return 0;
}
