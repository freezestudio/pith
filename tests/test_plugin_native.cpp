#include "plugin/host.hpp"
#include "platform/process.hpp"

#include "base/base64.hpp"
#include "base/crypto.hpp"
#include "base/ed25519.hpp"
#include "plugin/signature.hpp"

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
           ("pith-native-plugin-test-" + std::to_string(pi::platform::process_id()) + "-" +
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

// 固定种子：签名测试不依赖随机数。
std::string test_seed() {
  std::string seed(32, '\0');
  for (std::size_t i = 0; i < seed.size(); ++i) {
    seed[i] = static_cast<char>(i * 11 + 5);
  }
  return seed;
}

void trust_test_key(const std::filesystem::path& agent_dir) {
  const auto public_key = pi::crypto::ed25519_public_key(test_seed());
  const std::string encoded = pi::base::base64_encode(
      std::string_view{reinterpret_cast<const char*>(public_key.data()), public_key.size()});
  const auto added = pi::plugin::TrustStore::add(agent_dir, "test-key", encoded);
  if (!added) {
    std::fprintf(stderr, "FAIL: 写入测试信任库: %s\n", added.error().message.c_str());
    ++g_failures;
  }
}

void sign_manifest(const std::filesystem::path& path) {
  const auto signed_result = pi::plugin::sign_manifest_file(path, test_seed(), "test-key");
  if (!signed_result) {
    std::fprintf(stderr, "FAIL: 签名测试清单: %s\n", signed_result.error().message.c_str());
    ++g_failures;
  }
}

} // namespace

int main() {
  TempDir dir;
  trust_test_key(dir.path);
  std::ifstream plugin_file{NATIVE_PLUGIN_PATH, std::ios::binary};
  const std::string plugin_bytes{std::istreambuf_iterator<char>(plugin_file),
                                 std::istreambuf_iterator<char>()};
  const std::string digest = pi::crypto::sha256_hex(plugin_bytes);
  const auto manifest = dir.path / "plugins" / "native-demo" / "pith-plugin.json";
  std::string manifest_text =
      R"json({"name":"native-demo","version":"1.0.0","apiVersion":1,"library":")json";
  manifest_text += NATIVE_PLUGIN_PATH;
  manifest_text += R"json(","capabilities":["tool","ui","event"],"sha256":")json";
  manifest_text += digest;
  manifest_text += R"json("})json";
  write_file(manifest, manifest_text);
  sign_manifest(manifest);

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
  const auto allowed_event =
      manager->intercept_session_event("session_before_switch", pi::agent::Json{{"path", "/tmp/x"}});
  check(allowed_event.allow, "native plugin: 会话事件放行");
  const auto blocked_event = manager->intercept_session_event(
      "session_before_switch", pi::agent::Json{{"path", "/tmp/blocked"}});
  check(!blocked_event.allow, "native plugin: 会话事件否决");
  const auto veto_new =
      manager->intercept_session_event("session_before_new", pi::agent::Json::object());
  check(!veto_new.allow, "native plugin: on_event 返回值否决");
  manager->stop();

  // workspace 沙箱下 native 插件默认跳过；显式开关才加载。
  std::vector<std::string> sandbox_warnings;
  auto sandboxed_manager = pi::plugin::Manager::start(
      dir.path, {}, false, {}, true, sandbox_warnings, {}, false, false);
  check(sandboxed_manager->tools().empty(), "native plugin: workspace 下默认跳过");
  bool sandbox_reported = false;
  for (const auto& warning : sandbox_warnings) {
    if (warning.find("workspace") != std::string::npos) {
      sandbox_reported = true;
    }
  }
  check(sandbox_reported, "native plugin: workspace 跳过有警告");
  sandboxed_manager->stop();

  TempDir bad_dir;
  const auto bad_manifest = bad_dir.path / "plugins" / "bad" / "pith-plugin.json";
  std::string bad_text =
      R"json({"name":"bad","apiVersion":1,"library":")json";
  bad_text += NATIVE_PLUGIN_PATH;
  bad_text += R"json(","sha256":")json";
  bad_text += std::string(64, '0');
  bad_text += R"json("})json";
  write_file(bad_manifest, bad_text);
  sign_manifest(bad_manifest);
  std::vector<std::string> bad_warnings;
  auto bad_manager = pi::plugin::Manager::start(bad_dir.path, {}, false, {}, true, bad_warnings);
  check(bad_manager->tools().empty(), "native plugin: 哈希不匹配拒绝加载");
  check(!bad_warnings.empty(), "native plugin: 哈希错误 warning");
  bad_manager->stop();

  TempDir unsigned_dir;
  const auto unsigned_manifest = unsigned_dir.path / "plugins" / "unsigned" / "pith-plugin.json";
  std::string unsigned_text = R"json({"name":"unsigned","apiVersion":1,"library":")json";
  unsigned_text += NATIVE_PLUGIN_PATH;
  unsigned_text += R"json(","sha256":")json";
  unsigned_text += digest;
  unsigned_text += R"json(","capabilities":["tool"]})json";
  write_file(unsigned_manifest, unsigned_text);
  std::vector<std::string> unsigned_warnings;
  auto unsigned_manager =
      pi::plugin::Manager::start(unsigned_dir.path, {}, false, {}, true, unsigned_warnings);
  check(unsigned_manager->tools().empty(), "native plugin: 未签名默认拒绝");
  bool unsigned_reported = false;
  for (const auto& warning : unsigned_warnings) {
    if (warning.find("未签名") != std::string::npos) {
      unsigned_reported = true;
    }
  }
  check(unsigned_reported, "native plugin: 未签名给出警告");
  unsigned_manager->stop();

  TempDir nocap_dir;
  const auto nocap_manifest = nocap_dir.path / "plugins" / "nocap" / "pith-plugin.json";
  std::string nocap_text = R"json({"name":"nocap","apiVersion":1,"library":")json";
  nocap_text += NATIVE_PLUGIN_PATH;
  nocap_text += R"json("})json";
  write_file(nocap_manifest, nocap_text);
  std::vector<std::string> nocap_warnings;
  // 未签名 + 显式放行：可加载但不注册工具。
  auto nocap_manager = pi::plugin::Manager::start(nocap_dir.path, {}, false, {}, true,
                                                  nocap_warnings, {}, true);
  check(nocap_manager->tools().empty(), "native plugin: 未声明 tool capability 不注册");
  nocap_manager->stop();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("plugin_native: all checks passed");
  return 0;
}
