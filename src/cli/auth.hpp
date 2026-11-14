#pragma once

// auth.json 凭据存储与 `pith auth` 子命令。

#include <filesystem>
#include <optional>
#include <string>

namespace pi::cli {

struct AuthCredential {
  std::string key;
  std::string base_url;
  bool oauth = false;
};

// 解析 provider 凭据；OAuth 过期时尝试刷新并写回 auth.json。
[[nodiscard]] std::optional<AuthCredential>
resolve_auth_credential(const std::filesystem::path& agent_dir, std::string_view provider);

// 便捷封装：只取 access token。
[[nodiscard]] std::optional<std::string> resolve_auth_key(const std::filesystem::path& agent_dir,
                                                          std::string_view provider);

// argv[0] == "auth"。
int run_auth_command(int argc, char** argv);

} // namespace pi::cli
