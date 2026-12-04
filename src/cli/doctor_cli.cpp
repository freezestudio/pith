#include "cli/doctor_cli.hpp"
#include "base/fs.hpp"

#include "base/version.hpp"
#include "auth/auth.hpp"
#include "config/paths.hpp"
#include "context/resources.hpp"
#include "context/settings.hpp"
#include "mcp/client.hpp"
#include "plugin/manifest.hpp"
#include "plugin/signature.hpp"
#include "platform/child_process.hpp"
#include "provider/models.hpp"
#include "tool_api/sandbox.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace pi::cli {

namespace {

struct Section {
  std::string name;
  Json items = Json::array();
};

class ReportBuilder {
public:
  explicit ReportBuilder(std::string version) : version_(std::move(version)) {}

  void begin(const std::string& name) {
    sections_.push_back(Section{name, Json::array()});
  }

  void info(const std::string& message) { add("info", message); }
  void warn(const std::string& message) {
    ++warnings_;
    add("warning", message);
  }
  void error(const std::string& message) {
    ++errors_;
    add("error", message);
  }

  [[nodiscard]] int warnings() const noexcept { return warnings_; }
  [[nodiscard]] int errors() const noexcept { return errors_; }

  [[nodiscard]] std::string text(const std::filesystem::path& cwd,
                                 const std::filesystem::path& agent_dir) const {
    std::string out = "pith doctor " + version_ + "\n";
    out += "cwd: " + pi::fs::to_utf8(cwd) + "\n";
    out += "agent: " + pi::fs::to_utf8(agent_dir) + "\n";
    for (const auto& section : sections_) {
      out += "\n[" + section.name + "]\n";
      for (const auto& item : section.items) {
        const std::string level = item.value("level", "info");
        std::string label = "ok";
        if (level == "warning") {
          label = "warn";
        } else if (level == "error") {
          label = "error";
        } else if (level == "info") {
          label = "info";
        }
        out += "  " + label + ": " + item.value("message", "") + "\n";
      }
    }
    out += "\nsummary: " + std::to_string(errors_) + " error(s), " +
           std::to_string(warnings_) + " warning(s)\n";
    return out;
  }

  [[nodiscard]] Json json(const std::filesystem::path& cwd,
                          const std::filesystem::path& agent_dir) const {
    Json sections = Json::array();
    for (const auto& section : sections_) {
      sections.push_back(Json{{"name", section.name}, {"items", section.items}});
    }
    return Json{{"version", version_},
                {"cwd", pi::fs::to_utf8(cwd)},
                {"agentDir", pi::fs::to_utf8(agent_dir)},
                {"sections", std::move(sections)},
                {"warnings", warnings_},
                {"errors", errors_}};
  }

private:
  void add(const std::string& level, const std::string& message) {
    if (sections_.empty()) {
      begin("general");
    }
    sections_.back().items.push_back(Json{{"level", level}, {"message", message}});
  }

  std::string version_;
  std::vector<Section> sections_;
  int warnings_ = 0;
  int errors_ = 0;
};

std::string env_key_for(std::string_view provider) {
  static const std::map<std::string, std::string> kKeys = {
      {"deepseek", "DEEPSEEK_API_KEY"}, {"openai", "OPENAI_API_KEY"},
      {"anthropic", "ANTHROPIC_API_KEY"}, {"google", "GOOGLE_API_KEY"},
      {"openrouter", "OPENROUTER_API_KEY"}, {"groq", "GROQ_API_KEY"},
      {"mistral", "MISTRAL_API_KEY"},     {"xai", "XAI_API_KEY"},
      {"together", "TOGETHER_API_KEY"},   {"fireworks", "FIREWORKS_API_KEY"},
      {"cerebras", "CEREBRAS_API_KEY"},   {"ollama", "OLLAMA_API_KEY"},
  };
  const auto it = kKeys.find(std::string{provider});
  if (it != kKeys.end()) {
    return it->second;
  }
  return "OPENAI_API_KEY";
}

bool settings_file_valid(const std::filesystem::path& path, bool& exists) {
  std::error_code ec;
  exists = std::filesystem::exists(path, ec);
  if (!exists) {
    return true;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  try {
    const Json root = Json::parse(in);
    return root.is_object();
  } catch (const std::exception&) {
    return false;
  }
}

Json default_settings() {
  return Json{
      {"defaultProvider", "deepseek"},
      {"defaultModel", "deepseek-flash"},
      {"defaultThinkingLevel", "high"},
      {"tuiMode", "fullscreen"},
      {"toolExecution", "parallel"},
      {"sandbox", "off"},
      {"permissions", Json{{"default", "allow"}}},
      {"compaction", Json{{"enabled", true}}},
  };
}

bool has_env_key(std::string_view name) {
  const char* value = std::getenv(std::string{name}.c_str());
  return value != nullptr && *value != '\0';
}

} // namespace

DoctorReport collect_doctor(const std::filesystem::path& cwd,
                            const std::filesystem::path& agent_dir) {
  ReportBuilder report{PITH_VERSION};
  const auto project_dir = cwd / ".pith";
  std::error_code ec;

  report.begin("paths");
  if (std::filesystem::is_directory(agent_dir, ec)) {
    report.info("agent 目录存在: " + pi::fs::to_utf8(agent_dir));
  } else {
    report.warn("agent 目录不存在（首次运行时自动创建）: " + pi::fs::to_utf8(agent_dir));
  }
  if (std::filesystem::is_directory(agent_dir / "sessions", ec)) {
    report.info("sessions 目录存在");
  } else {
    report.warn("sessions 目录不存在（首次保存会话时创建）");
  }
  if (std::filesystem::is_directory(project_dir, ec)) {
    report.info("项目配置目录存在: " + pi::fs::to_utf8(project_dir));
  } else {
    report.info("项目配置目录不存在（可选）");
  }

  const auto settings = context::load_settings(agent_dir);
  report.begin("settings");
  bool settings_exists = false;
  if (!settings_file_valid(agent_dir / "settings.json", settings_exists)) {
    report.error("settings.json 解析失败（可用 --fix --fix-settings 备份并重建）");
  } else if (!settings_exists) {
    report.info("settings.json 不存在（使用内置默认）");
  }
  if (settings.default_model.empty()) {
    report.info("未设置默认模型（使用内置默认）");
  } else {
    report.info("默认模型: " + settings.default_model);
  }
  if (!settings.default_provider.empty()) {
    report.info("默认 provider: " + settings.default_provider);
  }

  report.begin("sandbox");
  const std::string sandbox_mode = settings.sandbox.empty() ? "off" : settings.sandbox;
  if (sandbox_mode == "workspace") {
    tool::SandboxConfig sandbox;
    sandbox.workspace_only = true;
    sandbox.root = cwd;
    const std::string backend = tool::sandbox_backend_name(sandbox);
    if (backend == "unavailable") {
      report.warn("工具沙箱 workspace：当前平台没有 OS 级写沙箱（仅应用层路径约束）");
    } else if (backend == "appcontainer") {
      report.info("工具沙箱 workspace（appcontainer；bash 使用 cmd shell）");
    } else {
      report.info("工具沙箱 workspace（" + backend + "）");
    }
  } else {
    report.info("工具沙箱 off（不做写入限制）");
  }

  report.begin("shell");
  const platform::ShellConfig shell = platform::default_shell();
  report.info("默认命令 shell: " + shell.display_name + " (" + pi::fs::to_utf8(shell.program) + ")");

  const bool trusted =
      context::get_project_trust(agent_dir, cwd) != context::TrustDecision::Untrusted;
  const bool has_local = context::project_has_local_resources(cwd, project_dir);
  report.begin("trust");
  if (has_local && !trusted) {
    report.warn("项目本地资源未信任（TUI /trust 或 --approve）");
  } else if (has_local) {
    report.info("项目本地资源已信任");
  } else {
    report.info("项目无本地资源");
  }

  report.begin("auth");
  const auto providers = auth::list_auth_providers(agent_dir);
  if (providers.empty()) {
    report.info("auth.json 无凭据");
  } else {
    std::string joined;
    for (const auto& provider : providers) {
      if (!joined.empty()) {
        joined += ", ";
      }
      joined += provider;
    }
    report.info("auth.json providers: " + joined);
  }
  std::string env_keys;
  for (const auto& provider : {"deepseek", "openai", "anthropic", "google", "openrouter",
                               "groq", "mistral", "xai"}) {
    const std::string name = env_key_for(provider);
    if (has_env_key(name)) {
      if (!env_keys.empty()) {
        env_keys += ", ";
      }
      env_keys += name;
    }
  }
  if (!env_keys.empty()) {
    report.info("环境变量凭据: " + env_keys);
  }

  std::vector<std::string> warnings;
  std::vector<provider::ModelDiagnostic> model_diagnostics;
  report.begin("models");
  auto registry = provider::ModelRegistry::load(agent_dir, project_dir, model_diagnostics, trusted);
  for (const auto& diagnostic : model_diagnostics) {
    report.error(provider::format_model_diagnostic(diagnostic));
  }
  const auto& models = registry.all();
  std::size_t provider_count = 0;
  std::string last_provider;
  for (const auto& model : models) {
    if (model.provider != last_provider) {
      ++provider_count;
      last_provider = model.provider;
    }
  }
  report.info("模型目录: " + std::to_string(models.size()) + " 个模型 / " +
              std::to_string(provider_count) + " 个 provider");
  const std::string pattern =
      !settings.default_model.empty() ? settings.default_model : "deepseek-flash";
  const auto resolved = registry.resolve(pattern, settings.default_provider);
  if (resolved.model == nullptr) {
    report.error("默认模型无法解析: " + pattern);
  } else {
    report.info("默认模型解析: " + resolved.model->provider + "/" + resolved.model->id);
    const bool has_auth =
        std::find(providers.begin(), providers.end(), resolved.model->provider) != providers.end();
    const bool has_env = has_env_key(env_key_for(resolved.model->provider));
    if (!has_auth && !has_env) {
      report.warn("默认模型缺少凭据（auth.json 或 " +
                  env_key_for(resolved.model->provider) + "）");
    }
  }

  warnings.clear();
  report.begin("mcp");
  const auto mcp_configs =
      mcp::load_all_configs(agent_dir, project_dir, warnings, trusted);
  for (const auto& warning : warnings) {
    report.warn("mcp.json: " + warning);
  }
  std::size_t enabled = 0;
  for (const auto& server : mcp_configs) {
    if (server.enabled && (!server.command.empty() || !server.url.empty())) {
      ++enabled;
    }
  }
  report.info("MCP server: " + std::to_string(enabled) + " 启用 / " +
              std::to_string(mcp_configs.size()) + " 配置");

  report.begin("plugins");
  const auto discovery = plugin::discover_plugins(agent_dir, project_dir, trusted, {}, true);
  for (const auto& warning : discovery.warnings) {
    report.error("插件清单: " + warning);
  }
  warnings.clear();
  const auto trust = plugin::TrustStore::load(agent_dir, project_dir, trusted, warnings);
  for (const auto& warning : warnings) {
    report.warn("插件信任库: " + warning);
  }
  std::size_t native_plugins = 0;
  std::size_t process_plugins = 0;
  for (const auto& manifest : discovery.plugins) {
    const bool native = !manifest.library.empty();
    if (native) {
      ++native_plugins;
    } else {
      ++process_plugins;
    }
    const auto check = plugin::check_signature(manifest, trust);
    if (native && manifest.sha256.empty()) {
      report.error("native 插件缺少 sha256: " + manifest.name);
    }
    if (native && check.state != plugin::SignatureState::Valid) {
      report.error("native 插件未通过验签: " + manifest.name + ": " + check.message);
    } else if (!native && check.state == plugin::SignatureState::Unsigned) {
      report.warn("进程外插件未签名: " + manifest.name);
    } else if (check.state == plugin::SignatureState::UnknownKey ||
               check.state == plugin::SignatureState::Invalid ||
               check.state == plugin::SignatureState::Malformed) {
      report.error("插件签名问题: " + manifest.name + ": " + check.message);
    }
  }
  report.info("插件: " + std::to_string(process_plugins) + " 进程外 / " +
              std::to_string(native_plugins) + " native");

  warnings.clear();
  report.begin("resources");
  auto resources = context::load_resources(agent_dir, project_dir, {}, {}, true, true, trusted);
  context::Resources agent_skills;
  context::load_agent_skills(agent_skills, cwd, trusted);
  context::merge_resources(resources, agent_skills);
  for (const auto& warning : resources.warnings) {
    report.warn("资源: " + warning);
  }
  report.info("skills: " + std::to_string(resources.skills.size()) + "，prompts: " +
              std::to_string(resources.templates.size()));

  DoctorReport out;
  out.text = report.text(cwd, agent_dir);
  out.json = report.json(cwd, agent_dir);
  out.warnings = report.warnings();
  out.errors = report.errors();
  return out;
}

std::vector<std::string> apply_doctor_fixes(const std::filesystem::path&,
                                            const std::filesystem::path& agent_dir,
                                            bool init_settings, bool fix_trust,
                                            bool fix_settings) {
  std::vector<std::string> fixes;
  std::error_code ec;
  if (!std::filesystem::is_directory(agent_dir, ec)) {
    std::filesystem::create_directories(agent_dir, ec);
    if (!ec) {
      std::filesystem::permissions(agent_dir, std::filesystem::perms::owner_all,
                                   std::filesystem::perm_options::replace, ec);
      ec.clear();
      fixes.push_back("created agent dir: " + pi::fs::to_utf8(agent_dir));
    }
  }
  const auto sessions = agent_dir / "sessions";
  if (!std::filesystem::is_directory(sessions, ec)) {
    std::filesystem::create_directories(sessions, ec);
    if (!ec) {
      fixes.push_back("created sessions dir: " + pi::fs::to_utf8(sessions));
    }
  }
  if (fix_trust) {
    const auto trust_path = agent_dir / "plugin-keys.json";
    std::ifstream in(trust_path, std::ios::binary);
    if (in) {
      Json root;
      bool valid = true;
      try {
        root = Json::parse(in);
      } catch (const std::exception&) {
        valid = false;
      }
      if (!valid) {
        in.close();
        const auto suffix = std::to_string(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
        const auto backup = pi::fs::from_utf8(pi::fs::to_utf8(trust_path) + ".bak-" + suffix);
        std::filesystem::rename(trust_path, backup, ec);
        if (!ec) {
          std::ofstream out(trust_path, std::ios::binary | std::ios::trunc);
          if (out) {
            out << R"({"keys": {}})";
            out << "\n";
            out.close();
            if (out.good()) {
              fixes.push_back("rebuilt plugin trust store (backup: " + pi::fs::to_utf8(backup) +
                              ")");
            }
          }
        }
      }
    }
  }
  const auto settings_path = agent_dir / "settings.json";
  bool settings_exists = false;
  const bool settings_ok = settings_file_valid(settings_path, settings_exists);
  auto write_default_settings = [&] {
    std::ofstream out(settings_path, std::ios::binary | std::ios::trunc);
    if (out) {
      out << default_settings().dump(2) << "\n";
      out.close();
      if (out.good()) {
        fixes.push_back("created settings template: " + pi::fs::to_utf8(settings_path));
      }
    }
  };
  if (fix_settings && settings_exists && !settings_ok) {
    const auto suffix = std::to_string(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    const auto backup = pi::fs::from_utf8(pi::fs::to_utf8(settings_path) + ".bak-" + suffix);
    std::filesystem::rename(settings_path, backup, ec);
    if (!ec) {
      fixes.push_back("backed up invalid settings.json: " + pi::fs::to_utf8(backup));
      write_default_settings();
    }
  } else if (init_settings && !settings_exists) {
    write_default_settings();
  }
  return fixes;
}

namespace {

constexpr const char* kDoctorUsage = R"(用法: pith doctor [选项]

选项:
  --json            以 JSON 输出报告
  --strict          警告也视为失败
  --fix             创建缺失的 agent/session 目录
  --init-settings   settings.json 缺失时写入最小默认模板（需 --fix）
  --fix-settings    备份并重建损坏的 settings.json（需 --fix）
  --fix-trust       备份并重建损坏的 plugin-keys.json（需 --fix）
  --fix-all         目录 + settings + 信任库一次修复（需 --fix 或单独使用）
  -h, --help        显示帮助
)";

} // namespace

int run_doctor_command(int argc, char** argv) {
  bool json = false;
  bool strict = false;
  bool fix = false;
  bool init_settings = false;
  bool fix_trust = false;
  bool fix_settings = false;
  bool fix_all = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--json") {
      json = true;
    } else if (arg == "--strict") {
      strict = true;
    } else if (arg == "--fix") {
      fix = true;
    } else if (arg == "--init-settings") {
      init_settings = true;
    } else if (arg == "--fix-trust") {
      fix_trust = true;
    } else if (arg == "--fix-settings") {
      fix_settings = true;
    } else if (arg == "--fix-all") {
      fix_all = true;
    } else if (arg == "--help" || arg == "-h") {
      std::cout << kDoctorUsage;
      return 0;
    } else {
      std::fprintf(stderr, "pith: 未知参数: %s\n%s", arg.c_str(), kDoctorUsage);
      return 2;
    }
  }
  if (fix_all) {
    fix = true;
    fix_settings = true;
    fix_trust = true;
  }
  if ((init_settings || fix_trust || fix_settings) && !fix) {
    std::fprintf(stderr, "pith: --init-settings/--fix-trust/--fix-settings 需要与 --fix 一起使用\n");
    return 2;
  }
  const auto cwd = std::filesystem::current_path();
  const auto agent_dir = config::default_agent_dir();
  std::vector<std::string> fixes;
  if (fix) {
    fixes = apply_doctor_fixes(cwd, agent_dir, init_settings, fix_trust, fix_settings);
  }
  auto report = collect_doctor(cwd, agent_dir);
  for (const auto& item : fixes) {
    report.json["fixes"].push_back(item);
  }
  if (json) {
    std::printf("%s\n", report.json.dump(2).c_str());
  } else {
    if (!fixes.empty()) {
      std::fputs("fixes:\n", stdout);
      for (const auto& item : fixes) {
        std::printf("  - %s\n", item.c_str());
      }
      std::fputs("\n", stdout);
    }
    std::fputs(report.text.c_str(), stdout);
  }
  if (report.errors > 0) {
    return 1;
  }
  return strict && report.warnings > 0 ? 1 : 0;
}

} // namespace pi::cli
