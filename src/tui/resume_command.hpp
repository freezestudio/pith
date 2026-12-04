#pragma once

// 构造 OSC 7577 的恢复命令。只保留恢复会话所需的限制/资源 flags；
// 模型、thinking、会话名由会话文件自身保存。

#include "config/options.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace pi::tui {

[[nodiscard]] std::vector<std::string>
build_resume_argv(const config::Options& options, const std::string& session_id,
                  const std::filesystem::path& session_path);

} // namespace pi::tui
