#pragma once

// 文件系统相关的平台边界：home、临时文件、原子写。
//
// 目标是把 "HOME/USERPROFILE"、"mkstemp"、"rename 覆盖" 这三类
// 平台差异收敛到一处；P1 会把 settings/session 的写入也切到这里。

#include "base/error.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace pi::platform {

// $HOME（POSIX）或 %USERPROFILE%（Windows）；不可用时返回空路径。
[[nodiscard]] std::filesystem::path home_dir();

// 把任意 UTF-8 文本净化成合法的单级文件名（不含路径分隔符）。
// POSIX 原样返回；Windows 替换 <>:"/\|?* 与控制字符、去掉尾随点和空格，
// 并避开 CON/PRN/AUX/NUL/COM1..9/LPT1..9 等保留名。
[[nodiscard]] std::string sanitize_filename(std::string_view utf8);

// 在系统临时目录创建唯一文件并返回路径；失败返回 Error。
// 等价于 mkstemp（POSIX）/ CreateFile(CREATE_NEW)（Windows）。
[[nodiscard]] Result<std::filesystem::path> make_temp_file(std::string_view prefix);

// 同目录临时文件 + fsync/FlushFileBuffers + 原子替换。
// mode 只在 POSIX 生效（Windows 用用户目录 ACL）。
[[nodiscard]] Result<void> atomic_write(const std::filesystem::path& target,
                                        std::string_view bytes, unsigned mode = 0600);

// 在 root 内创建目录并写入 target，拒绝逃逸出工作区。
// POSIX：从 root 逐级 openat(O_NOFOLLOW)，避免检查与写入之间的符号链接替换。
// Windows：路径规范化 + 前缀校验（应用层约束；P2 再接受限令牌）。
[[nodiscard]] Result<void> write_confined(const std::filesystem::path& target,
                                          std::string_view bytes,
                                          const std::filesystem::path& root);

// 收紧文件权限。POSIX chmod；Windows 依赖用户目录 ACL（P2 再补受限 ACL），
// 这里是无操作。
[[nodiscard]] Result<void> restrict_permissions(const std::filesystem::path& target,
                                               unsigned mode = 0600);

// path 是否在 root 内（含 root 本身）。Windows/macOS 大小写不敏感。
[[nodiscard]] bool path_is_within(const std::filesystem::path& root,
                                  const std::filesystem::path& path);

} // namespace pi::platform
