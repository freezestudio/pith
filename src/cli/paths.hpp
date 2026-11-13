#pragma once

// 会话文件路径规则：与 pi 一致，按 cwd 分目录。

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pi::cli {

[[nodiscard]] std::filesystem::path default_session_dir();

// /home/freeze/Codes/pith → --home-freeze-Codes-pith--
[[nodiscard]] std::string encode_cwd(const std::filesystem::path& cwd);

[[nodiscard]] std::filesystem::path new_session_path(const std::filesystem::path& session_dir,
                                                     const std::filesystem::path& cwd);

// 按文件名（时间戳前缀）升序。
[[nodiscard]] std::vector<std::filesystem::path>
list_sessions(const std::filesystem::path& session_dir, const std::filesystem::path& cwd);

[[nodiscard]] std::optional<std::filesystem::path>
latest_session(const std::filesystem::path& session_dir, const std::filesystem::path& cwd);

} // namespace pi::cli
