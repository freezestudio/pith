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
    "tools": [
      {"name": "echo", "description": "Echo", "parameters": {"type": "object"}}
    ]
  })json");

  std::vector<std::string> warnings;
  auto manager = pi::plugin::Manager::start(dir.path, {}, false, {}, true, warnings);
  check(warnings.empty(), "plugin host: 无 warning");
  check(manager->tools().size() == 1, "plugin host: 加载一个工具");
  if (!manager->tools().empty()) {
    pi::agent::ToolContext context;
    const auto result =
        manager->tools()[0]->execute(pi::agent::Json{{"text", "hi"}}, context);
    check(!result.is_error && result.text == "echo: hi", "plugin host: 工具调用");
  }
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
