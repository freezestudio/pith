#pragma once

// 文件类工具共用的小工具：路径解析与文本读取。

#include "base/error.hpp"
#include "tool_api/sandbox.hpp"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace pi::tool {

// 支持 "~/"、绝对路径与相对 cwd 的路径。
[[nodiscard]] std::filesystem::path resolve_path(std::string_view raw,
                                                 const std::filesystem::path& cwd);

// 读取整个文件；失败时返回 Error。
[[nodiscard]] Result<std::string> read_text_file(const std::filesystem::path& path);

// 写入整个文件（自动创建父目录）。
//
// workspace 沙箱开启时按 fd 逐级打开/创建父目录（openat + O_NOFOLLOW），
// 最终文件也通过同一个 fd 写入，避免 “先 canonicalize 检查、再按路径打开”
// 之间被 rename/symlink 调包（TOCTOU）；沙箱关闭时保持普通写入语义。
[[nodiscard]] Result<void> write_text_file(const std::filesystem::path& path,
                                           std::string_view content,
                                           const SandboxConfig& sandbox);

// 工具输出共用的上限（与 pi 一致）。
inline constexpr std::size_t kToolMaxLines = 2000;
inline constexpr std::size_t kToolOutputMaxBytes = 50 * 1024;

struct TruncatedHead {
  std::string content;
  bool truncated = false;
  // "lines" 或 "bytes"。
  std::string truncated_by;
  std::size_t total_lines = 0;
  std::size_t total_bytes = 0;
  std::size_t output_lines = 0;
  std::size_t output_bytes = 0;
  bool first_line_exceeds_limit = false;
  bool last_line_partial = false;
};

// 保留前 max_lines 行 / max_bytes 字节（先到者生效），按整行裁剪。
[[nodiscard]] TruncatedHead truncate_head(std::string_view text,
                                          std::size_t max_lines = kToolMaxLines,
                                          std::size_t max_bytes = kToolOutputMaxBytes);

// 保留尾部 max_lines 行 / max_bytes 字节；单行超限时保留该行尾部。
[[nodiscard]] TruncatedHead truncate_tail(std::string_view text,
                                          std::size_t max_lines = kToolMaxLines,
                                          std::size_t max_bytes = kToolOutputMaxBytes);

// 与 pi 一致的尺寸文案（50.0KB / 1.2MB）。
[[nodiscard]] std::string format_size(std::size_t bytes);

// 按 UTF-8 码点截断（不切断多字节序列），截断时追加 "... [truncated]"。
[[nodiscard]] std::string truncate_chars(std::string_view text, std::size_t max_chars);

} // namespace pi::tool
