#include "cli/auth.hpp"

#include "context/prompt.hpp"
#include "provider/types.hpp"

#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <system_error>
#include <vector>

namespace pi::cli {

namespace {

using Json = provider::Json;

const char* kUsage = "用法:\n"
                     "  pith auth list\n"
                     "  pith auth check [provider]\n"
                     "  pith auth login <provider>\n"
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
  try {
    out = Json::parse(in);
  } catch (const std::exception&) {
    return false;
  }
  return out.is_object();
}

bool write_auth(const std::filesystem::path& path, const Json& auth, std::string& error) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) {
    error = "无法创建 agent 目录: " + ec.message();
    return false;
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "无法写入 auth.json";
    return false;
  }
  out << auth.dump(2) << '\n';
  out.flush();
  if (!out) {
    error = "写入 auth.json 失败";
    return false;
  }
  std::filesystem::permissions(
      path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
      std::filesystem::perm_options::replace, ec);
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
  std::string key;
  if (type == "oauth") {
    key = entry.value("access", "");
    const auto expires = entry.find("expires");
    if (key.empty()) {
      return {};
    }
    if (expires != entry.end() && expires->is_number()) {
      std::int64_t expiry = expires->get<std::int64_t>();
      if (expiry > 0 && expiry < 10'000'000'000LL) {
        expiry *= 1000;
      }
      const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
      if (expiry > 0 && expiry <= now) {
        return {}; // 需要 refresh；当前未实现 OAuth 刷新。
      }
    }
    return key;
  }
  if (const auto it = entry.find("key"); it != entry.end() && it->is_string()) {
    key = it->get<std::string>();
  } else if (const auto api_key_it = entry.find("apiKey");
             api_key_it != entry.end() && api_key_it->is_string()) {
    key = api_key_it->get<std::string>();
  }
  return resolve_secret(key);
}

} // namespace

std::optional<std::string> resolve_auth_key(const std::filesystem::path& agent_dir,
                                            std::string_view provider) {
  if (agent_dir.empty() || provider.empty()) {
    return std::nullopt;
  }
  Json auth;
  if (!read_auth(agent_dir / "auth.json", auth)) {
    return std::nullopt;
  }
  const auto it = auth.find(std::string{provider});
  if (it == auth.end()) {
    return std::nullopt;
  }
  const std::string key = provider_key(*it);
  if (key.empty()) {
    return std::nullopt;
  }
  return key;
}

int run_auth_command(int argc, char** argv) {
  const auto agent_dir = context::default_agent_dir();
  const auto path = agent_dir / "auth.json";

  if (argc < 2 || std::string_view{argv[1]} == "--help" || std::string_view{argv[1]} == "-h") {
    std::cout << kUsage;
    return argc < 2 ? 2 : 0;
  }
  const std::string command = argv[1];

  Json auth;
  const bool exists = read_auth(path, auth);
  if (!exists && command != "login") {
    std::cout << "auth.json 不存在或为空: " << path.native() << '\n';
    if (command == "list" || command == "check") {
      return 0;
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
      std::cout << provider << "  type=" << type << "  source=" << source << '\n';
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
    for (const auto& provider : providers) {
      const auto key = resolve_auth_key(agent_dir, provider);
      std::cout << provider << ": " << (key ? "OK" : "MISSING") << '\n';
    }
    return 0;
  }

  if (command == "login") {
    if (argc < 3) {
      std::cerr << kUsage;
      return 2;
    }
    const std::string provider = argv[2];
    const char* from_env = std::getenv("PITH_API_KEY");
    std::string key = from_env == nullptr ? std::string{} : std::string{from_env};
    if (key.empty()) {
      char* input = ::getpass("API key: ");
      key = input == nullptr ? std::string{} : std::string{input};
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
    std::cout << "saved " << provider << " to " << path.native() << '\n';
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

} // namespace pi::cli
