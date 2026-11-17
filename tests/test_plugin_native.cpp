#include "plugin/host.hpp"

#include "base/crypto.hpp"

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
  std::ifstream plugin_file{NATIVE_PLUGIN_PATH, std::ios::binary};
  const std::string plugin_bytes{std::istreambuf_iterator<char>(plugin_file),
                                 std::istreambuf_iterator<char>()};
  const std::string digest = pi::crypto::sha256_hex(plugin_bytes);
  const auto manifest = dir.path / "plugins" / "native-demo" / "pith-plugin.json";
  std::string manifest_text =
      R"json({"name":"native-demo","version":"1.0.0","apiVersion":1,"library":")json";
  manifest_text += NATIVE_PLUGIN_PATH;
  manifest_text += R"json(","capabilities":["tool","ui"],"sha256":")json";
  manifest_text += digest;
  manifest_text += R"json("})json";
  write_file(manifest, manifest_text);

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

  TempDir bad_dir;
  const auto bad_manifest = bad_dir.path / "plugins" / "bad" / "pith-plugin.json";
  std::string bad_text =
      R"json({"name":"bad","apiVersion":1,"library":")json";
  bad_text += NATIVE_PLUGIN_PATH;
  bad_text += R"json(","sha256":")json";
  bad_text += std::string(64, '0');
  bad_text += R"json("})json";
  write_file(bad_manifest, bad_text);
  std::vector<std::string> bad_warnings;
  auto bad_manager = pi::plugin::Manager::start(bad_dir.path, {}, false, {}, true, bad_warnings);
  check(bad_manager->tools().empty(), "native plugin: 哈希不匹配拒绝加载");
  check(!bad_warnings.empty(), "native plugin: 哈希错误 warning");
  bad_manager->stop();

  TempDir nocap_dir;
  const auto nocap_manifest = nocap_dir.path / "plugins" / "nocap" / "pith-plugin.json";
  std::string nocap_text = R"json({"name":"nocap","apiVersion":1,"library":")json";
  nocap_text += NATIVE_PLUGIN_PATH;
  nocap_text += R"json("})json";
  write_file(nocap_manifest, nocap_text);
  std::vector<std::string> nocap_warnings;
  auto nocap_manager =
      pi::plugin::Manager::start(nocap_dir.path, {}, false, {}, true, nocap_warnings);
  check(nocap_manager->tools().empty(), "native plugin: 未声明 tool capability 不注册");
  nocap_manager->stop();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("plugin_native: all checks passed");
  return 0;
}
