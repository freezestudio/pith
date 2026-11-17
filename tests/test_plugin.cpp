#include "pith/plugin/plugin_v1.h"
#include "plugin/manifest.hpp"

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
           ("pith-plugin-test-" + std::to_string(std::rand()));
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
    "capabilities": ["tool", "event"],
    "tools": [
      {"name": "demo_echo", "description": "Echo", "parameters": {"type": "object"}}
    ]
  })json");

  const auto manifest = pi::plugin::load_manifest(manifest_path);
  check(manifest.has_value(), "plugin: 清单解析");
  if (manifest) {
    check(manifest->name == "demo" && manifest->args.size() == 1, "plugin: 字段");
    check(manifest->tools.size() == 1 && manifest->tools[0].name == "demo_echo", "plugin: 工具");
    check(manifest->capabilities.size() == 2, "plugin: capabilities");
    check(manifest->sandbox == "workspace", "plugin: sandbox");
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
