#include "cli/plugin_cli.hpp"
#include "base/fs.hpp"

#include "base/base64.hpp"
#include "base/crypto.hpp"
#include "base/ed25519.hpp"
#include "config/paths.hpp"
#include "plugin/signature.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace pi::cli {

namespace {

std::filesystem::path plugin_root(bool local) {
  if (local) {
    return std::filesystem::current_path() / ".pith" / "plugins";
  }
  return config::default_agent_dir() / "plugins";
}

std::string shell_quote(std::string_view text) {
  std::string out{"'"};
  for (char c : text) {
    if (c == '\'') {
      out += "'\\''";
    } else {
      out.push_back(c);
    }
  }
  out.push_back('\'');
  return out;
}

bool is_git_source(std::string_view raw) {
  return raw.starts_with("file://") || raw.starts_with("http://") || raw.starts_with("https://") || raw.starts_with("ssh://") ||
         raw.starts_with("git@") || raw.ends_with(".git");
}

struct TempClone {
  std::filesystem::path path;
  ~TempClone() {
    if (!path.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(path, ec);
    }
  }
};

std::filesystem::path manifest_path_for(const std::string& raw) {
  std::filesystem::path path{raw};
  std::error_code ec;
  if (std::filesystem::is_directory(path, ec)) {
    return path / "pith-plugin.json";
  }
  return path;
}

int run_add(int argc, char** argv) {
  std::string raw;
  bool local = false;
  bool force = false;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-l" || arg == "--local") {
      local = true;
    } else if (arg == "--force") {
      force = true;
    } else if (raw.empty()) {
      raw = arg;
    } else {
      std::fprintf(stderr, "pith: 参数过多\n");
      return 2;
    }
  }
  if (raw.empty()) {
    std::fprintf(stderr, "pith: 用法: pith plugin add <path> [-l] [--force]\n");
    return 2;
  }

  TempClone clone;
  std::filesystem::path source;
  std::filesystem::path manifest_path;
  if (is_git_source(raw)) {
    clone.path = std::filesystem::temp_directory_path() /
                 ("pith-plugin-clone-" + std::to_string(std::rand()));
    const std::string command = "git clone --depth 1 " + shell_quote(raw) + " " +
                                shell_quote(pi::fs::to_utf8(clone.path)) + " >/dev/null 2>&1";
    if (std::system(command.c_str()) != 0) {
      std::fprintf(stderr, "pith: git clone 失败: %s\n", raw.c_str());
      return 1;
    }
    source = clone.path;
    manifest_path = clone.path / "pith-plugin.json";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(manifest_path, ec)) {
      for (const auto& entry : std::filesystem::directory_iterator(
               clone.path, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (entry.is_directory() &&
            std::filesystem::is_regular_file(entry.path() / "pith-plugin.json", ec)) {
          manifest_path = entry.path() / "pith-plugin.json";
          source = entry.path();
          break;
        }
      }
    }
  } else {
    source = pi::fs::from_utf8(raw);
    manifest_path = manifest_path_for(raw);
  }

  auto manifest = plugin::load_manifest(manifest_path);
  if (!manifest) {
    std::fprintf(stderr, "pith: %s\n", manifest.error().message.c_str());
    return 1;
  }

  const auto destination = plugin_root(local) / manifest->name;
  std::error_code ec;
  if (std::filesystem::exists(destination, ec) && !force) {
    std::fprintf(stderr, "pith: 插件已存在: %s（使用 --force 覆盖）\n",
                 pi::fs::to_utf8(destination).c_str());
    return 1;
  }
  std::filesystem::remove_all(destination, ec);
  std::filesystem::create_directories(destination, ec);
  if (ec) {
    std::fprintf(stderr, "pith: 无法创建目录: %s\n", ec.message().c_str());
    return 1;
  }

  const auto source_dir =
      std::filesystem::is_directory(source, ec) ? source : manifest_path.parent_path();
  std::filesystem::copy(source_dir, destination,
                        std::filesystem::copy_options::recursive |
                            std::filesystem::copy_options::overwrite_existing,
                        ec);
  if (ec) {
    std::fprintf(stderr, "pith: 复制插件失败: %s\n", ec.message().c_str());
    return 1;
  }
  std::cout << "installed " << manifest->name << " -> " << pi::fs::to_utf8(destination) << '\n';
  return 0;
}

int run_remove(int argc, char** argv) {
  std::string name;
  bool local = false;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-l" || arg == "--local") {
      local = true;
    } else if (name.empty()) {
      name = arg;
    } else {
      std::fprintf(stderr, "pith: 参数过多\n");
      return 2;
    }
  }
  if (name.empty()) {
    std::fprintf(stderr, "pith: 用法: pith plugin remove <name> [-l]\n");
    return 2;
  }
  const auto destination = plugin_root(local) / name;
  std::error_code ec;
  if (!std::filesystem::exists(destination, ec)) {
    std::fprintf(stderr, "pith: 插件不存在: %s\n", name.c_str());
    return 1;
  }
  std::filesystem::remove_all(destination, ec);
  if (ec) {
    std::fprintf(stderr, "pith: 删除失败: %s\n", ec.message().c_str());
    return 1;
  }
  std::cout << "removed " << name << '\n';
  return 0;
}

int run_list(bool json) {
  const auto agent_dir = config::default_agent_dir();
  const auto project_dir = std::filesystem::current_path() / ".pith";
  const auto discovery = plugin::discover_plugins(agent_dir, project_dir, true, {}, true);
  std::vector<std::string> warnings;
  const auto trust = plugin::TrustStore::load(agent_dir, project_dir, true, warnings);
  std::cout << format_plugin_list(discovery, json, &trust);
  return 0;
}

std::filesystem::path default_key_file() {
  return config::default_agent_dir() / "plugin-key.json";
}

int run_keygen(int argc, char** argv) {
  std::filesystem::path out;
  std::string key_id;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--out" || arg == "-o") {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "pith: --out 需要路径\n");
        return 2;
      }
      out = argv[++i];
    } else if (arg == "--key-id") {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "pith: --key-id 需要值\n");
        return 2;
      }
      key_id = argv[++i];
    } else {
      std::fprintf(stderr, "pith: 未知参数: %s\n", arg.c_str());
      return 2;
    }
  }
  if (out.empty()) {
    out = default_key_file();
  }
  auto key = plugin::generate_key_file(out, key_id);
  if (!key) {
    std::fprintf(stderr, "pith: %s\n", key.error().message.c_str());
    return 1;
  }
  std::cout << "keyId: " << key->key_id << '\n'
            << "publicKey: " << key->public_key << '\n'
            << "keyFile: " << pi::fs::to_utf8(out) << "\n"
            << "下一步: pith plugin trust " << pi::fs::to_utf8(out) << '\n';
  return 0;
}

int run_sign(int argc, char** argv) {
  std::string raw;
  std::filesystem::path key_path;
  std::string key_id;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--key") {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "pith: --key 需要路径\n");
        return 2;
      }
      key_path = argv[++i];
    } else if (arg == "--key-id") {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "pith: --key-id 需要值\n");
        return 2;
      }
      key_id = argv[++i];
    } else if (raw.empty()) {
      raw = arg;
    } else {
      std::fprintf(stderr, "pith: 参数过多\n");
      return 2;
    }
  }
  if (raw.empty()) {
    std::fprintf(stderr, "pith: 用法: pith plugin sign <path> [--key <key.json>] [--key-id <id>]\n");
    return 2;
  }
  if (key_path.empty()) {
    key_path = default_key_file();
  }
  auto key = plugin::read_key_file(key_path);
  if (!key) {
    std::fprintf(stderr, "pith: %s（先运行 pith plugin keygen）\n", key.error().message.c_str());
    return 1;
  }
  if (!key_id.empty()) {
    key->key_id = key_id;
  }
  const auto seed = base::base64_decode(key->seed);
  if (!seed || seed->size() != 32) {
    std::fprintf(stderr, "pith: 密钥文件中的 privateKey 无效\n");
    return 1;
  }
  const auto manifest_path = manifest_path_for(raw);
  auto signed_result = plugin::sign_manifest_file(manifest_path, *seed, key->key_id);
  if (!signed_result) {
    std::fprintf(stderr, "pith: %s\n", signed_result.error().message.c_str());
    return 1;
  }
  std::cout << "signed " << pi::fs::to_utf8(manifest_path) << " (keyId " << key->key_id << ")\n"
            << "下一步: pith plugin trust " << pi::fs::to_utf8(key_path) << '\n';
  return 0;
}

int run_trust(int argc, char** argv) {
  std::string raw;
  std::string key_id;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--key-id") {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "pith: --key-id 需要值\n");
        return 2;
      }
      key_id = argv[++i];
    } else if (raw.empty()) {
      raw = arg;
    } else {
      std::fprintf(stderr, "pith: 参数过多\n");
      return 2;
    }
  }
  if (raw.empty()) {
    std::fprintf(stderr, "pith: 用法: pith plugin trust <key.json|base64 公钥> [--key-id <id>]\n");
    return 2;
  }
  std::string public_key;
  std::error_code ec;
  if (std::filesystem::is_regular_file(raw, ec)) {
    auto key = plugin::read_key_file(raw);
    if (key) {
      public_key = key->public_key;
      if (key_id.empty()) {
        key_id = key->key_id;
      }
    } else {
      // 兼容只含 base64 公钥的 .pub 文件。
      std::ifstream in(raw, std::ios::binary);
      std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
      while (!text.empty() && (text.back() == '\n' || text.back() == '\r' ||
                               text.back() == ' ')) {
        text.pop_back();
      }
      const auto decoded = base::base64_decode(text);
      if (!decoded || decoded->size() != 32) {
        std::fprintf(stderr, "pith: %s\n", key.error().message.c_str());
        return 1;
      }
      public_key = text;
    }
  } else {
    public_key = raw;
  }
  if (key_id.empty()) {
    key_id = "key-" + pi::crypto::sha256_hex(public_key).substr(0, 8);
  }
  const auto added =
      plugin::TrustStore::add(config::default_agent_dir(), key_id, public_key);
  if (!added) {
    std::fprintf(stderr, "pith: %s\n", added.error().message.c_str());
    return 1;
  }
  std::cout << "trusted " << key_id << " -> "
            << pi::fs::to_utf8((config::default_agent_dir() / "plugin-keys.json")) << '\n';
  return 0;
}

void print_usage() {
  std::cout << "用法:\n"
               "  pith plugin list [--json]          列出插件\n"
               "  pith plugin add <path> [-l] [--force]\n"
               "                                     安装本地插件目录/清单\n"
               "  pith plugin remove <name> [-l]     删除插件\n"
               "  pith plugin keygen [--out <file>] [--key-id <id>]\n"
               "                                     生成 Ed25519 签名密钥\n"
               "  pith plugin sign <path> [--key <file>] [--key-id <id>]\n"
               "                                     签名插件清单\n"
               "  pith plugin trust <key.json|base64> [--key-id <id>]\n"
               "                                     信任签名公钥\n"
               "  pith plugin doctor [--json] [--strict]\n"
               "                                     插件体检（签名/哈希/清单）\n"
               "  pith plugin --help                 显示帮助\n";
}

} // namespace

std::string format_plugin_list(const plugin::PluginDiscovery& discovery, bool json,
                               const plugin::TrustStore* trust) {
  if (json) {
    Json plugins = Json::array();
    for (const auto& manifest : discovery.plugins) {
      Json tools = Json::array();
      for (const auto& tool : manifest.tools) {
        tools.push_back(tool.name);
      }
      Json entry{{"name", manifest.name},
                 {"version", manifest.version},
                 {"apiVersion", manifest.api_version},
                 {"command", manifest.command},
                 {"library", pi::fs::to_utf8(manifest.library)},
                 {"args", manifest.args},
                 {"capabilities", manifest.capabilities},
                 {"tools", std::move(tools)},
                 {"source", pi::fs::to_utf8(manifest.source)}};
      if (trust != nullptr) {
        const auto check = plugin::check_signature(manifest, *trust);
        entry["signature"] = Json{{"state", plugin::to_string(check.state)},
                                  {"keyId", check.key_id},
                                  {"message", check.message}};
      }
      plugins.push_back(std::move(entry));
    }
    Json out = Json{{"plugins", std::move(plugins)}};
    if (!discovery.warnings.empty()) {
      out["warnings"] = discovery.warnings;
    }
    return out.dump(2) + "\n";
  }

  std::string out;
  if (discovery.plugins.empty()) {
    out = "没有已安装的插件\n";
  } else {
    for (const auto& manifest : discovery.plugins) {
      out += manifest.name + " " + manifest.version + "  api=" +
             std::to_string(manifest.api_version) + "\n";
      out += "  source: " + pi::fs::to_utf8(manifest.source) + "\n";
      if (trust != nullptr) {
        const auto check = plugin::check_signature(manifest, *trust);
        out += "  signature: ";
        out += plugin::to_string(check.state);
        if (!check.key_id.empty()) {
          out += " (" + check.key_id + ")";
        }
        out += "\n";
      }
      if (!manifest.command.empty()) {
        out += "  command: " + manifest.command + "\n";
      }
      if (!manifest.library.empty()) {
        out += "  library: " + pi::fs::to_utf8(manifest.library) + "\n";
      }
      for (const auto& capability : manifest.capabilities) {
        out += "  capability: " + capability + "\n";
      }
      for (const auto& tool : manifest.tools) {
        out += "  tool: " + tool.name;
        if (!tool.description.empty()) {
          out += "  " + tool.description;
        }
        out += "\n";
      }
    }
  }
  for (const auto& warning : discovery.warnings) {
    out += "warning: " + warning + "\n";
  }
  return out;
}

namespace {

struct DoctorProblem {
  bool error = false;
  std::string message;
};

} // namespace

std::string format_plugin_doctor(const plugin::PluginDiscovery& discovery,
                                 const plugin::TrustStore& trust, bool json, int& warnings,
                                 int& errors) {
  warnings = 0;
  errors = 0;
  std::vector<std::vector<DoctorProblem>> problems;
  problems.reserve(discovery.plugins.size());
  std::size_t native_count = 0;
  std::map<std::string, std::size_t> names;

  for (const auto& manifest : discovery.plugins) {
    ++names[manifest.name];
    std::vector<DoctorProblem> issues;
    const bool native = !manifest.library.empty();
    if (native) {
      ++native_count;
    }
    const auto check = plugin::check_signature(manifest, trust);
    if (native && manifest.sha256.empty()) {
      issues.push_back(DoctorProblem{true, "native 插件缺少 sha256"});
    }
    if (native && check.state != plugin::SignatureState::Valid) {
      issues.push_back(DoctorProblem{true, "native 插件未通过签名校验: " + check.message});
    } else if (!native && check.state == plugin::SignatureState::Unsigned) {
      issues.push_back(DoctorProblem{false, "进程外插件未签名"});
    } else if (check.state == plugin::SignatureState::UnknownKey ||
               check.state == plugin::SignatureState::Invalid ||
               check.state == plugin::SignatureState::Malformed) {
      issues.push_back(DoctorProblem{true, check.message});
    }
    for (const auto& issue : issues) {
      if (issue.error) {
        ++errors;
      } else {
        ++warnings;
      }
    }
    problems.push_back(std::move(issues));
  }
  for (const auto& [name, count] : names) {
    if (count > 1) {
      ++errors;
      for (std::size_t i = 0; i < discovery.plugins.size(); ++i) {
        if (discovery.plugins[i].name == name) {
          problems[i].push_back(DoctorProblem{true, "插件名重复: " + name});
        }
      }
    }
  }

  if (json) {
    Json plugins = Json::array();
    for (std::size_t i = 0; i < discovery.plugins.size(); ++i) {
      const auto& manifest = discovery.plugins[i];
      const auto check = plugin::check_signature(manifest, trust);
      Json issues = Json::array();
      for (const auto& issue : problems[i]) {
        issues.push_back(Json{{"level", issue.error ? "error" : "warning"},
                              {"message", issue.message}});
      }
      Json tools = Json::array();
      for (const auto& tool : manifest.tools) {
        tools.push_back(tool.name);
      }
      plugins.push_back(Json{
          {"name", manifest.name},
          {"version", manifest.version},
          {"native", !manifest.library.empty()},
          {"source", pi::fs::to_utf8(manifest.source)},
          {"library", pi::fs::to_utf8(manifest.library)},
          {"command", manifest.command},
          {"sha256", manifest.sha256},
          {"capabilities", manifest.capabilities},
          {"tools", std::move(tools)},
          {"signature", Json{{"state", plugin::to_string(check.state)},
                             {"keyId", check.key_id},
                             {"message", check.message}}},
          {"problems", std::move(issues)}});
    }
    Json out{{"plugins", std::move(plugins)},
             {"nativeCount", native_count},
             {"trustKeys", trust.keys().size()},
             {"warnings", warnings},
             {"errors", errors}};
    if (!discovery.warnings.empty()) {
      out["discoveryWarnings"] = discovery.warnings;
    }
    return out.dump(2) + "\n";
  }

  std::string out;
  out += "plugins: " + std::to_string(discovery.plugins.size()) + "（native " +
         std::to_string(native_count) + " / process " +
         std::to_string(discovery.plugins.size() - native_count) + "）\n";
  out += "trust keys: " + std::to_string(trust.keys().size()) + "\n";
  for (const auto& warning : discovery.warnings) {
    out += "error: " + warning + "\n";
  }
  for (std::size_t i = 0; i < discovery.plugins.size(); ++i) {
    const auto& manifest = discovery.plugins[i];
    const auto check = plugin::check_signature(manifest, trust);
    out += "\n" + manifest.name + " " + manifest.version +
           (manifest.library.empty() ? " [process]" : " [native]") + "\n";
    out += "  source: " + pi::fs::to_utf8(manifest.source) + "\n";
    if (!manifest.command.empty()) {
      out += "  command: " + manifest.command + "\n";
    }
    if (!manifest.library.empty()) {
      out += "  library: " + pi::fs::to_utf8(manifest.library) + "\n";
    }
    if (!manifest.sha256.empty()) {
      out += "  sha256: " + manifest.sha256 + "\n";
    }
    if (!manifest.capabilities.empty()) {
      std::string capabilities;
      for (const auto& capability : manifest.capabilities) {
        if (!capabilities.empty()) {
          capabilities += ",";
        }
        capabilities += capability;
      }
      out += "  capabilities: " + capabilities + "\n";
    }
    if (!manifest.tools.empty()) {
      out += "  tools: ";
      for (std::size_t t = 0; t < manifest.tools.size(); ++t) {
        if (t != 0) {
          out += ", ";
        }
        out += manifest.tools[t].name;
      }
      out += "\n";
    }
    out += "  signature: ";
    out += plugin::to_string(check.state);
    if (!check.key_id.empty()) {
      out += " (" + check.key_id + ")";
    }
    out += "\n";
    for (const auto& issue : problems[i]) {
      out += std::string{"  "} + (issue.error ? "ERROR" : "WARN") + ": " + issue.message + "\n";
    }
  }
  out += "\nsummary: " + std::to_string(errors) + " error(s), " + std::to_string(warnings) +
         " warning(s)\n";
  return out;
}

int run_doctor(bool json, bool strict) {
  const auto agent_dir = config::default_agent_dir();
  const auto project_dir = std::filesystem::current_path() / ".pith";
  const auto discovery = plugin::discover_plugins(agent_dir, project_dir, true, {}, true);
  std::vector<std::string> warnings;
  const auto trust = plugin::TrustStore::load(agent_dir, project_dir, true, warnings);
  int doctor_warnings = 0;
  int doctor_errors = 0;
  std::cout << format_plugin_doctor(discovery, trust, json, doctor_warnings, doctor_errors);
  if (doctor_errors > 0) {
    return 1;
  }
  return strict && doctor_warnings > 0 ? 1 : 0;
}

int run_plugin_command(int argc, char** argv) {
  if (argc < 2) {
    print_usage();
    return 2;
  }
  const std::string command = argv[1];
  if (command == "--help" || command == "-h" || command == "help") {
    print_usage();
    return 0;
  }
  // `pith plugin <sub> --help` 也按文档返回用法（此前会被当成未知参数）。
  for (int i = 2; i < argc; ++i) {
    const std::string_view arg{argv[i]};
    if (arg == "--help" || arg == "-h") {
      print_usage();
      return 0;
    }
  }
  if (command == "list") {
    bool json = false;
    for (int i = 2; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "--json") {
        json = true;
      } else {
        std::fprintf(stderr, "pith: 未知参数: %s\n", arg.c_str());
        return 2;
      }
    }
    return run_list(json);
  }
  if (command == "add") {
    return run_add(argc, argv);
  }
  if (command == "remove" || command == "uninstall") {
    return run_remove(argc, argv);
  }
  if (command == "keygen") {
    return run_keygen(argc, argv);
  }
  if (command == "sign") {
    return run_sign(argc, argv);
  }
  if (command == "trust") {
    return run_trust(argc, argv);
  }
  if (command == "doctor") {
    bool json = false;
    bool strict = false;
    for (int i = 2; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "--json") {
        json = true;
      } else if (arg == "--strict") {
        strict = true;
      } else {
        std::fprintf(stderr, "pith: 未知参数: %s\n", arg.c_str());
        return 2;
      }
    }
    return run_doctor(json, strict);
  }
  std::fprintf(stderr, "pith: 未知 plugin 子命令: %s\n", command.c_str());
  print_usage();
  return 2;
}

} // namespace pi::cli
