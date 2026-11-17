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
           ("pith-native-plugin-test-" + std::to_string(std::rand()));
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
  const auto manifest = dir.path / "plugins" / "native-demo" / "pith-plugin.json";
  write_file(manifest, std::string{R"json({
    "name": "native-demo",
    "version": "1.0.0",
    "apiVersion": 1,
    "library": ")json"} +
                           NATIVE_PLUGIN_PATH + R"json("
  })json");

  std::vector<std::string> warnings;
  auto manager = pi::plugin::Manager::start(dir.path, {}, false, {}, true, warnings);
  check(warnings.empty(), "native plugin: 无 warning");
  check(manager->tools().size() == 2, "native plugin: 注册工具");
  pi::agent::ToolContext context;
  for (const auto& tool : manager->tools()) {
    if (tool->name() == "native_echo") {
      const auto result = tool->execute(pi::agent::Json{{"text", "hi"}}, context);
      check(!result.is_error && result.text.find("native:") != std::string::npos,
            "native plugin: 工具调用");
    }
  }
  manager->set_ui_handler([](const pi::Json& request) {
    check(request.value("kind", "") == "confirm", "native plugin: ui 请求参数");
    return pi::Result<pi::Json>{pi::Json{{"value", "yes"}}};
  });
  for (const auto& tool : manager->tools()) {
    if (tool->name() == "native_ask") {
      const auto result = tool->execute(pi::agent::Json::object(), context);
      check(!result.is_error && result.text == "native-ui: yes", "native plugin: ui 请求");
    }
  }
  manager->stop();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("plugin_native: all checks passed");
  return 0;
}
