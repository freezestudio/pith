#include "cli/plugin_cli.hpp"
#include "platform/process.hpp"
#include "base/fs.hpp"

#include <cstdio>
#include <cstdlib>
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

} // namespace

int main() {
  pi::plugin::PluginDiscovery discovery;
  pi::plugin::PluginManifest manifest;
  manifest.name = "demo";
  manifest.version = "1.2.3";
  manifest.command = "demo-plugin";
  manifest.capabilities = {"tool"};
  manifest.tools.push_back(pi::plugin::PluginToolSpec{"echo", "Echo text", pi::Json::object()});
  manifest.source = "/tmp/pith-plugin.json";
  discovery.plugins.push_back(manifest);

  const std::string text = pi::cli::format_plugin_list(discovery, false);
  check(text.find("demo 1.2.3") != std::string::npos, "plugin cli: 名称/版本");
  check(text.find("tool: echo") != std::string::npos, "plugin cli: 工具");

  const std::string json = pi::cli::format_plugin_list(discovery, true);
  check(json.find("\"plugins\"") != std::string::npos, "plugin cli: json");
  check(json.find("\"name\": \"demo\"") != std::string::npos, "plugin cli: json 名称");

  pi::plugin::PluginDiscovery empty;
  check(pi::cli::format_plugin_list(empty, false).find("没有") != std::string::npos,
        "plugin cli: 空列表");

  const auto root = std::filesystem::temp_directory_path() /
                    ("pith-plugin-cli-" + std::to_string(pi::platform::process_id()) + "-" +
                     std::to_string(std::rand()));
  const auto source = root / "source";
  const auto agent = root / "agent";
  std::filesystem::create_directories(source);
  {
    std::ofstream out(source / "pith-plugin.json", std::ios::binary);
    out << R"json({"name":"demo","version":"1.0.0","apiVersion":1,"command":"demo"})json";
  }
  pi::platform::set_env("PITH_AGENT_DIR", pi::fs::to_utf8(agent).c_str());
  auto run = [](std::vector<std::string> args) {
    std::vector<char*> argv;
    for (auto& arg : args) {
      argv.push_back(arg.data());
    }
    return pi::cli::run_plugin_command(static_cast<int>(argv.size()), argv.data());
  };
  check(run({"plugin", "add", pi::fs::to_utf8(source)}) == 0, "plugin cli: add");
  check(std::filesystem::exists(agent / "plugins" / "demo" / "pith-plugin.json"),
        "plugin cli: add 落盘");
  check(run({"plugin", "remove", "demo"}) == 0, "plugin cli: remove");
  check(!std::filesystem::exists(agent / "plugins" / "demo"), "plugin cli: remove 删除");

  std::filesystem::create_directories(agent / "plugins" / "unsigned");
  {
    std::ofstream out(agent / "plugins" / "unsigned" / "pith-plugin.json", std::ios::binary);
    out << R"json({"name":"unsigned","version":"1.0.0","apiVersion":1,"command":"demo"})json";
  }
  check(run({"plugin", "doctor"}) == 0, "plugin cli: doctor warning 默认不失败");
  check(run({"plugin", "doctor", "--strict"}) == 1, "plugin cli: doctor warning 在 strict 下失败");
  std::filesystem::remove_all(agent / "plugins" / "unsigned");

  pi::plugin::TrustStore empty_trust;
  check(pi::cli::format_plugin_list(discovery, false, &empty_trust)
                .find("signature: unsigned") != std::string::npos,
        "plugin cli: 未签名状态");

  const auto key_file = root / "key.json";
  check(run({"plugin", "keygen", "--out", pi::fs::to_utf8(key_file), "--key-id", "cli-test"}) == 0,
        "plugin cli: keygen");
  check(std::filesystem::exists(key_file), "plugin cli: keygen 落盘");
  check(run({"plugin", "trust", pi::fs::to_utf8(key_file)}) == 0, "plugin cli: trust");
  check(std::filesystem::exists(agent / "plugin-keys.json"), "plugin cli: trust 落盘");
  check(run({"plugin", "sign", pi::fs::to_utf8(source), "--key", pi::fs::to_utf8(key_file)}) == 0,
        "plugin cli: sign");

  auto signed_manifest = pi::plugin::load_manifest(source / "pith-plugin.json");
  check(static_cast<bool>(signed_manifest), "plugin cli: 签名后清单可解析");
  std::vector<std::string> trust_warnings;
  const auto trust = pi::plugin::TrustStore::load(agent, {}, false, trust_warnings);
  check(pi::plugin::check_signature(*signed_manifest, trust).state ==
            pi::plugin::SignatureState::Valid,
        "plugin cli: 签名有效");

  {
    pi::plugin::PluginDiscovery doc;
    doc.plugins.push_back(*signed_manifest);
    int warnings = 0;
    int errors = 0;
    const std::string text =
        pi::cli::format_plugin_doctor(doc, trust, false, warnings, errors);
    check(warnings == 0 && errors == 0, "plugin cli: doctor 已签名无问题");
    check(text.find("signature: valid") != std::string::npos, "plugin cli: doctor 签名状态");

    auto plain = *signed_manifest;
    plain.name = "plain";
    plain.signature = {};
    doc.plugins.push_back(plain);
    const std::string mixed =
        pi::cli::format_plugin_doctor(doc, trust, false, warnings, errors);
    check(warnings == 1 && errors == 0, "plugin cli: doctor 未签名进程外仅告警");
    check(mixed.find("WARN: 进程外插件未签名") != std::string::npos,
          "plugin cli: doctor 告警文本");

    auto native = plain;
    native.name = "native";
    native.command.clear();
    native.library = "/tmp/native.so";
    native.sha256 = std::string(64, '0');
    doc.plugins.push_back(native);
    const std::string json_text =
        pi::cli::format_plugin_doctor(doc, trust, true, warnings, errors);
    check(errors >= 1, "plugin cli: doctor native 未签名报错");
    check(json_text.find("\"native\": true") != std::string::npos,
          "plugin cli: doctor json native");
  }

  if (std::system("git --version >/dev/null 2>&1") == 0) {
    const auto repo = root / "repo";
    std::filesystem::create_directories(repo);
    {
      std::ofstream out(repo / "pith-plugin.json", std::ios::binary);
      out << R"json({"name":"git-demo","version":"1.0.0","apiVersion":1,"command":"demo"})json";
    }
    const std::string init =
        "git -C " + pi::fs::to_utf8(repo) + " init -q && git -C " + pi::fs::to_utf8(repo) +
        " config user.email t@example.com && git -C " + pi::fs::to_utf8(repo) +
        " config user.name test && git -C " + pi::fs::to_utf8(repo) + " add . && git -C " +
        pi::fs::to_utf8(repo) + " commit -qm init";
    if (std::system(init.c_str()) == 0) {
      check(run({"plugin", "add", "file://" + pi::fs::to_utf8(repo)}) == 0, "plugin cli: git add");
      check(std::filesystem::exists(agent / "plugins" / "git-demo" / "pith-plugin.json"),
            "plugin cli: git add 落盘");
    }
  }
  pi::platform::unset_env("PITH_AGENT_DIR");
  std::error_code ec;
  std::filesystem::remove_all(root, ec);

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("plugin_cli: all checks passed");
  return 0;
}
