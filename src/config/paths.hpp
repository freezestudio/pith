#pragma once

// 会话文件路径规则：与 pi 一致，按 cwd 分目录。

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pi::config {

// 默认 agent 目录：$PITH_AGENT_DIR，否则 ~/.pith。
[[nodiscard]] std::filesystem::path default_agent_dir();

// pi 的 agent 目录：$PI_CODING_AGENT_DIR，否则 ~/.pi/agent；不可用返回空。
[[nodiscard]] std::filesystem::path pi_agent_dir();

[[nodiscard]] std::filesystem::path default_session_dir();

// /home/freeze/Codes/pith → --home-freeze-Codes-pith--
[[nodiscard]] std::string encode_cwd(const std::filesystem::path& cwd);

[[nodiscard]] std::filesystem::path new_session_path(const std::filesystem::path& session_dir,
                                                     const std::filesystem::path& cwd);

// 指定会话 ID 的新路径（timestamp_<id>.jsonl）。
[[nodiscard]] std::filesystem::path
new_session_path_for_id(const std::filesystem::path& session_dir, const std::filesystem::path& cwd,
                        std::string_view id);

// 按文件名（时间戳前缀）升序。
[[nodiscard]] std::vector<std::filesystem::path>
list_sessions(const std::filesystem::path& session_dir, const std::filesystem::path& cwd);

[[nodiscard]] std::optional<std::filesystem::path>
latest_session(const std::filesystem::path& session_dir, const std::filesystem::path& cwd);

// 解析 --session / --fork 的引用：绝对路径、相对 cwd 路径，或在
// session_dir 下按文件名/ID 子串匹配。多义时返回 nullopt 并写 error。
[[nodiscard]] std::optional<std::filesystem::path>
resolve_session_reference(const std::filesystem::path& session_dir,
                          const std::filesystem::path& cwd, std::string_view reference,
                          std::string& error);

// 复制整个会话到 dest，写入新的 session id/timestamp/cwd。失败抛异常。
void fork_session(const std::filesystem::path& source, const std::filesystem::path& dest,
                  const std::filesystem::path& cwd);

} // namespace pi::config
