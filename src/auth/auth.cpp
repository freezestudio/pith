#include "auth/auth.hpp"
#include "base/base64.hpp"
#include "base/fs.hpp"

#include "auth/callback_server.hpp"
#include "auth/oauth.hpp"
#include "config/paths.hpp"
#include "platform/dpapi.hpp"
#include "platform/fsutil.hpp"
#include "platform/process.hpp"
#include "provider/models.hpp"
#include "provider/types.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <system_error>
#include <vector>

namespace pi::auth {

namespace {

using Json = provider::Json;

const char* kUsage = "用法:\n"
                     "  pith auth list\n"
                     "  pith auth check [provider]\n"
                     "  pith auth login <provider>     # github-copilot 设备码；anthropic 浏览器 PKCE\n"
                     "  pith auth refresh <provider>\n"
                     "  pith auth logout <provider>\n";

std::string resolve_secret(std::string value) {
  if (value.starts_with("$$")) {
    return "$" + value.substr(2);
  }
  if (value.starts_with("${") && value.ends_with("}")) {
    const std::string name = value.substr(2, value.size() - 3);
    const char* env = std::getenv(name.c_str());
    return env == nullptr ? std::string{} : std::string{env};
  }
  if (value.starts_with("$") && value.size() > 1) {
    const char* env = std::getenv(value.c_str() + 1);
    return env == nullptr ? std::string{} : std::string{env};
  }
  return value;
}

bool read_auth(const std::filesystem::path& path, Json& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  static constexpr std::string_view kDpapiHeader = "PITH-DPAPI-1";
  if (text.starts_with(kDpapiHeader)) {
    const std::size_t newline = text.find(static_cast<char>(10));
    if (newline == std::string::npos) {
      return false;
    }
    const auto decoded = pi::base::base64_decode(std::string_view{text}.substr(newline + 1));
    if (!decoded) {
      return false;
    }
    const auto plain = pi::platform::dpapi_unprotect(*decoded);
    if (!plain) {
      return false;
    }
    text = *plain;
  }
  try {
    out = Json::parse(text);
  } catch (const std::exception&) {
    return false;
  }
  return out.is_object();
}

// auth check 与运行时一致：auth.json 之外还接受 PITH_API_KEY 与 provider
// 对应的环境变量（copilot/azure/anthropic 等有专用变量名）。
bool env_credential_available(std::string_view provider) {
  const auto has_env = [](std::string_view name) {
    if (name.empty()) {
      return false;
    }
    const char* value = std::getenv(std::string{name}.c_str());
    return value != nullptr && *value != '\0';
  };
  if (has_env("PITH_API_KEY")) {
    return true;
  }
  std::vector<std::string> names;
  const std::string provider_env = provider::provider_env_key(provider);
  if (!provider_env.empty()) {
    names.push_back(provider_env);
  }
  if (provider == "anthropic") {
    names.push_back("ANTHROPIC_AUTH_TOKEN");
    names.push_back("ANTHROPIC_OAUTH_TOKEN");
  } else if (provider == "google" || provider == "gemini") {
    names.push_back("GEMINI_API_KEY");
    names.push_back("GOOGLE_API_KEY");
  } else if (provider == "azure" || provider == "azure-openai") {
    names.push_back("AZURE_OPENAI_API_KEY");
  }
  if (provider_env.empty()) {
    names.push_back("OPENAI_API_KEY");
    names.push_back("DEEPSEEK_API_KEY");
  }
  for (const auto& name : names) {
    if (has_env(name)) {
      return true;
    }
  }
  return false;
}

bool write_auth(const std::filesystem::path& path, const Json& auth, std::string& error) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) {
    error = "无法创建 agent 目录: " + ec.message();
    return false;
  }

  std::string text = dump_json(auth, 2) + "\n";
  if (platform::get_env("PITH_AUTH_DPAPI").value_or("") == "1") {
    if (!platform::dpapi_available()) {
      error = "PITH_AUTH_DPAPI=1 但当前平台不支持 DPAPI";
      return false;
    }
    const auto encrypted = platform::dpapi_protect(text);
    if (!encrypted) {
      error = encrypted.error().message;
      return false;
    }
    text = "PITH-DPAPI-1\n" + pi::base::base64_encode(*encrypted) + "\n";
  }
  // 同目录临时文件 + fsync + 原子替换（POSIX rename / Windows MoveFileEx）。
  if (const auto written = platform::atomic_write(path, text, 0600); !written) {
    error = "写入 auth.json 失败: " + written.error().message;
    return false;
  }
  return true;
}

std::string provider_key(const Json& entry) {
  if (entry.is_string()) {
    return resolve_secret(entry.get<std::string>());
  }
  if (!entry.is_object()) {
    return {};
  }
  const std::string type = entry.value("type", "api_key");
  if (type == "oauth") {
    return entry.value("access", "");
  }
  std::string key;
  if (const auto it = entry.find("key"); it != entry.end() && it->is_string()) {
    key = it->get<std::string>();
  } else if (const auto api_key_it = entry.find("apiKey");
             api_key_it != entry.end() && api_key_it->is_string()) {
    key = api_key_it->get<std::string>();
  }
  return resolve_secret(key);
}

} // namespace

std::optional<AuthCredential> resolve_auth_credential(const std::filesystem::path& agent_dir,
                                                      std::string_view provider) {
  if (agent_dir.empty() || provider.empty()) {
    return std::nullopt;
  }
  const std::filesystem::path path = agent_dir / "auth.json";
  Json auth;
  if (!read_auth(path, auth)) {
    return std::nullopt;
  }
  const auto it = auth.find(std::string{provider});
  if (it == auth.end()) {
    return std::nullopt;
  }

  Json& entry = it.value();
  const bool oauth = entry.is_object() && entry.value("type", "api_key") == "oauth";
  if (oauth) {
    std::string access = entry.value("access", std::string{});
    const bool refreshable = !entry.value("refresh", std::string{}).empty();
    if ((access.empty() || credential_expired(entry)) && refreshable) {
      if (auto refreshed = refresh_oauth_entry(std::string{provider}, entry)) {
        entry = *refreshed;
        access = entry.value("access", std::string{});
        std::string write_error;
        write_auth(path, auth, write_error);
      }
    }
    if (access.empty() || credential_expired(entry)) {
      return std::nullopt;
    }
    AuthCredential credential;
    credential.key = std::move(access);
    credential.base_url = entry.value("baseUrl", std::string{});
    credential.oauth = true;
    return credential;
  }

  const std::string key = provider_key(entry);
  if (key.empty()) {
    return std::nullopt;
  }
  AuthCredential credential;
  credential.key = key;
  return credential;
}

std::optional<std::string> resolve_auth_key(const std::filesystem::path& agent_dir,
                                            std::string_view provider) {
  const auto credential = resolve_auth_credential(agent_dir, provider);
  if (!credential) {
    return std::nullopt;
  }
  return credential->key;
}

Result<void> save_auth_api_key(const std::filesystem::path& agent_dir, std::string_view provider,
                               std::string_view key) {
  if (provider.empty() || key.empty()) {
    return fail("provider 或 key 为空");
  }
  const auto path = agent_dir / "auth.json";
  Json auth = Json::object();
  (void)read_auth(path, auth);
  auth[std::string{provider}] = Json{{"type", "api_key"}, {"key", std::string{key}}};
  std::string error;
  if (!write_auth(path, auth, error)) {
    return fail(std::move(error));
  }
  return {};
}

Result<void> remove_auth_provider(const std::filesystem::path& agent_dir,
                                  std::string_view provider) {
  const auto path = agent_dir / "auth.json";
  Json auth = Json::object();
  if (!read_auth(path, auth)) {
    return {};
  }
  auth.erase(std::string{provider});
  std::string error;
  if (!write_auth(path, auth, error)) {
    return fail(std::move(error));
  }
  return {};
}

std::vector<std::string> list_auth_providers(const std::filesystem::path& agent_dir) {
  std::vector<std::string> providers;
  Json auth;
  if (!read_auth(agent_dir / "auth.json", auth)) {
    return providers;
  }
  for (auto it = auth.begin(); it != auth.end(); ++it) {
    providers.push_back(it.key());
  }
  return providers;
}

int run_auth_command(int argc, char** argv) {
  const auto agent_dir = config::default_agent_dir();
  const auto path = agent_dir / "auth.json";

  if (argc < 2 || std::string_view{argv[1]} == "--help" || std::string_view{argv[1]} == "-h") {
    std::cout << kUsage;
    return argc < 2 ? 2 : 0;
  }
  const std::string command = argv[1];
  // 与顶层命令一致：`pith auth <sub> --help` 返回用法。
  for (int i = 2; i < argc; ++i) {
    const std::string_view arg{argv[i]};
    if (arg == "--help" || arg == "-h") {
      std::cout << kUsage;
      return 0;
    }
  }

  Json auth;
  const bool exists = read_auth(path, auth);
  if (!exists && command != "login") {
    // check 指定了 provider 时仍要继续并检查环境变量；无参数时没有可枚举项。
    if (command == "list") {
      std::cout << "auth.json 不存在或为空: " << pi::fs::to_utf8(path) << '\n';
      return 0;
    }
    if (command == "check" && argc < 3) {
      std::cout << "auth.json 不存在或为空: " << pi::fs::to_utf8(path) << '\n';
      return 1;
    }
  }

  if (command == "list") {
    for (auto it = auth.begin(); it != auth.end(); ++it) {
      const std::string provider = it.key();
      const std::string type =
          it.value().is_object() ? it.value().value("type", "api_key") : "api_key";
      std::string source = "-";
      if (it.value().is_object()) {
        if (const auto key = it.value().find("key"); key != it.value().end() && key->is_string()) {
          const std::string value = key->get<std::string>();
          source = value.starts_with("$") ? value : "literal";
        } else if (it.value().contains("access")) {
          source = "oauth";
        }
      } else if (it.value().is_string()) {
        source = "literal";
      }
      std::cout << provider << "  type=" << type << "  source=" << source;
      if (type == "oauth") {
        std::cout << "  " << (credential_expired(it.value()) ? "expired" : "valid");
      }
      std::cout << '\n';
    }
    return 0;
  }

  if (command == "check") {
    std::vector<std::string> providers;
    if (argc >= 3) {
      providers.emplace_back(argv[2]);
    } else {
      for (auto it = auth.begin(); it != auth.end(); ++it) {
        providers.push_back(it.key());
      }
    }
    bool missing = false;
    for (const auto& provider : providers) {
      const auto credential = resolve_auth_credential(agent_dir, provider);
      const bool from_env = !credential && env_credential_available(provider);
      std::cout << provider << ": " << ((credential || from_env) ? "OK" : "MISSING");
      if (credential && credential->oauth) {
        std::cout << " (oauth)";
      } else if (from_env) {
        std::cout << " (env)";
      }
      std::cout << '\n';
      if (!credential && !from_env) {
        missing = true;
      }
    }
    return missing ? 1 : 0;
  }

  if (command == "refresh") {
    if (argc < 3) {
      std::cerr << kUsage;
      return 2;
    }
    const std::string provider = argv[2];
    const auto it = auth.find(provider);
    if (it == auth.end()) {
      std::cerr << "pith: auth.json 中没有 " << provider << '\n';
      return 1;
    }
    std::string error;
    auto refreshed = refresh_oauth_entry(provider, it.value());
    if (!refreshed) {
      std::cerr << "pith: " << refreshed.error().message << '\n';
      return 1;
    }
    it.value() = *refreshed;
    if (!write_auth(path, auth, error)) {
      std::cerr << "pith: " << error << '\n';
      return 1;
    }
    std::cout << "refreshed " << provider << '\n';
    return 0;
  }

  if (command == "login") {
    if (argc < 3) {
      std::cerr << kUsage;
      return 2;
    }
    const std::string provider = argv[2];
    if (provider == "github-copilot" || provider == "copilot") {
      const char* enterprise_env = std::getenv("PITH_COPILOT_ENTERPRISE");
      const std::string enterprise = enterprise_env == nullptr ? std::string{} : enterprise_env;
      auto credential = login_github_copilot(
          github_copilot_endpoints(enterprise), 15 * 60 * 1000,
          [](const DeviceCode& device) {
            std::cout << "打开 " << device.verification_uri << " 并输入代码 " << device.user_code
                      << '\n';
            std::cout.flush();
          },
          true);
      if (!credential) {
        std::cerr << "pith: " << credential.error().message << '\n';
        return 1;
      }
      auth[provider] = *credential;
      std::string error;
      if (!write_auth(path, auth, error)) {
        std::cerr << "pith: " << error << '\n';
        return 1;
      }
      std::cout << "saved " << provider << " (oauth) to " << pi::fs::to_utf8(path) << '\n';
      return 0;
    }
    if (provider == "anthropic" || provider == "claude") {
      AnthropicOAuth config;
      if (const char* env = std::getenv("PITH_ANTHROPIC_TOKEN_URL"); env != nullptr) {
        config.token_url = env;
      }
      if (const char* env = std::getenv("PITH_ANTHROPIC_AUTHORIZE_URL"); env != nullptr) {
        config.authorize_url = env;
      }
      const bool paste_only = [] {
        const char* env = std::getenv("PITH_OAUTH_PASTE");
        return env != nullptr && *env != '\0' && std::string_view{env} != "0";
      }();

      std::unique_ptr<OAuthCallbackServer> server;
      if (!paste_only) {
        auto started = OAuthCallbackServer::start("/callback", config.callback_port);
        if (!started) {
          started = OAuthCallbackServer::start("/callback", 0);
        }
        if (started) {
          server = std::move(*started);
        }
      }
      const AnthropicLoginStart start =
          server ? anthropic_login_start(config, server->redirect_uri())
                 : anthropic_login_start(config,
                                         "https://platform.claude.com/oauth/code/callback");
      std::cout << "在浏览器打开以下地址完成登录：\n" << start.url << "\n\n";
      if (server) {
        std::cout << "等待本地回调 " << start.redirect_uri << "（Ctrl+C 取消）\n";
      } else {
        std::cout << "无法启动本地回调服务器，请粘贴 Anthropic 显示的授权码：\n";
      }
      std::cout.flush();

      std::string code;
      std::string state = start.state;
      if (server) {
        auto callback = server->wait(5 * 60 * 1000);
        if (!callback) {
          std::cerr << "pith: " << callback.error().message << '\n';
          return 1;
        }
        if (!callback->error.empty()) {
          std::cerr << "pith: 授权失败: " << callback->error;
          if (!callback->error_description.empty()) {
            std::cerr << " (" << callback->error_description << ")";
          }
          std::cerr << '\n';
          return 1;
        }
        code = callback->code;
        state = callback->state;
      } else {
        std::string input;
        if (!std::getline(std::cin, input) || input.empty()) {
          std::cerr << "pith: 授权码为空\n";
          return 1;
        }
        const AnthropicLoginStart parsed = anthropic_parse_redirect(start, input);
        code = parsed.code;
        state = parsed.state;
      }

      auto credential = anthropic_exchange_code(config, start, code, state);
      if (!credential) {
        std::cerr << "pith: " << credential.error().message << '\n';
        return 1;
      }
      auth["anthropic"] = *credential;
      std::string error;
      if (!write_auth(path, auth, error)) {
        std::cerr << "pith: " << error << '\n';
        return 1;
      }
      std::cout << "saved anthropic (oauth) to " << pi::fs::to_utf8(path) << '\n';
      return 0;
    }

    const char* from_env = std::getenv("PITH_API_KEY");
    std::string key = from_env == nullptr ? std::string{} : std::string{from_env};
    if (key.empty()) {
      key = platform::read_password("API key: ");
    }
    if (key.empty()) {
      std::cerr << "pith: API key 为空\n";
      return 2;
    }
    auth[provider] = Json{{"type", "api_key"}, {"key", key}};
    std::string error;
    if (!write_auth(path, auth, error)) {
      std::cerr << "pith: " << error << '\n';
      return 1;
    }
    std::cout << "saved " << provider << " to " << pi::fs::to_utf8(path) << '\n';
    return 0;
  }

  if (command == "logout") {
    if (argc < 3) {
      std::cerr << kUsage;
      return 2;
    }
    auth.erase(std::string{argv[2]});
    std::string error;
    if (!write_auth(path, auth, error)) {
      std::cerr << "pith: " << error << '\n';
      return 1;
    }
    std::cout << "removed " << argv[2] << '\n';
    return 0;
  }

  std::cerr << "pith: 未知 auth 子命令: " << command << "\n" << kUsage;
  return 2;
}

} // namespace pi::auth
