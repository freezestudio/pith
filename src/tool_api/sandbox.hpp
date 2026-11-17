#pragma once

// 工具执行边界：
//   - 文件工具：workspace 模式下 write/edit 只能写工作区；
//   - bash：workspace 模式下在 macOS 用 sandbox-exec、Linux 用 landlock
//     限制写路径，并把 TMPDIR 指向工作区内的临时目录。
//
// 沙箱只限制文件写入；读与网络仍由底层权限决定。内核后端不可用时 fail closed。

#include <filesystem>
#include <optional>
#include <string>

namespace pi::tool {

struct SandboxConfig {
  bool workspace_only = false;
  // 工作区根（通常为 cwd）；workspace_only 时必须非空。
  std::filesystem::path root;
};

[[nodiscard]] bool sandbox_enabled(const SandboxConfig& config) noexcept;

// 检查目标路径是否允许写入；允许返回 nullopt，否则返回错误文案。
[[nodiscard]] std::optional<std::string> check_write_path(const std::filesystem::path& path,
                                                          const SandboxConfig& config);

// bash 沙箱后端名称（none / sandbox-exec / landlock / unavailable）。
[[nodiscard]] std::string sandbox_backend_name(const SandboxConfig& config);

// 工作区内的临时目录（workspace 模式创建并返回；否则空）。
[[nodiscard]] std::filesystem::path ensure_sandbox_temp_dir(const SandboxConfig& config,
                                                            std::string& error);

// macOS sandbox-exec 的 profile；其他平台返回空。
[[nodiscard]] std::string sandbox_exec_profile(const SandboxConfig& config);

// 在 fork 后的子进程、exec 前调用（Linux landlock）。成功返回 true。
[[nodiscard]] bool apply_bash_sandbox(const SandboxConfig& config, std::string& error);

} // namespace pi::tool
