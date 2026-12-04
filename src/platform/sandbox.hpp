#pragma once

// 工作区写沙箱后端：Linux landlock / macOS sandbox-exec / Windows 不可用。
//
// 业务层只关心“后端名称 + 能否应用 + macOS profile 文本”，平台差异全部
// 收敛在这里。

#include "base/error.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace pi::platform {

// "landlock" / "sandbox-exec" / "unavailable"
[[nodiscard]] std::string write_sandbox_backend();

// POSIX fork 后、exec 前调用；Windows 返回错误（应用层约束仍在 tool 层）。
[[nodiscard]] Result<void> apply_write_sandbox(const std::filesystem::path& root);

// macOS sandbox-exec profile；其他平台返回空串。
[[nodiscard]] std::string write_sandbox_profile(const std::filesystem::path& root);

// `PITH_SANDBOX_READ_PATHS`（Windows 用 `;` 分隔）：额外授予 AppContainer
// 只读/执行的目录或文件，供用户目录下的 node/python/pwsh 等工具使用。
[[nodiscard]] std::vector<std::filesystem::path> sandbox_read_paths();

// 把只读目录前缀加入 PATH，让沙箱内可以直接用 `python` / `node` 等命令，
// 避免绝对路径需要祖先 traverse。
[[nodiscard]] std::string sandbox_path_env(
    const std::vector<std::filesystem::path>& read_paths);

} // namespace pi::platform
