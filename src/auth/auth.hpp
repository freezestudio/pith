#pragma once

// auth.json 凭据存储与 `pith auth` 子命令。

#include "base/error.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pi::auth {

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

// 写入/覆盖 API key 凭据；provider 为 auth.json 的键名。
Result<void> save_auth_api_key(const std::filesystem::path& agent_dir, std::string_view provider,
                               std::string_view key);

// 删除 provider 凭据（不存在也视为成功）。
Result<void> remove_auth_provider(const std::filesystem::path& agent_dir,
                                  std::string_view provider);

// 列出 auth.json 中已配置的 provider。
[[nodiscard]] std::vector<std::string> list_auth_providers(const std::filesystem::path& agent_dir);

// argv[0] == "auth"。
int run_auth_command(int argc, char** argv);

} // namespace pi::auth
