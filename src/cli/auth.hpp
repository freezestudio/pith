#pragma once

// auth.json 凭据存储与 `pith auth` 子命令。

#include <filesystem>
#include <optional>
#include <string>

namespace pi::cli {

// 解析 provider 的 API key（支持 $ENV/${ENV}/$$ 字面量）。
[[nodiscard]] std::optional<std::string> resolve_auth_key(const std::filesystem::path& agent_dir,
                                                          std::string_view provider);

// argv[0] == "auth"。
int run_auth_command(int argc, char** argv);

} // namespace pi::cli
