#pragma once

// 文件类工具共用的小工具：路径解析与文本读取。

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace pi::tool {

// 支持 "~/"、绝对路径与相对 cwd 的路径。
[[nodiscard]] std::filesystem::path resolve_path(std::string_view raw,
                                                 const std::filesystem::path& cwd);

// 读取整个文件；失败时返回空串并填充 error。
[[nodiscard]] std::string read_text_file(const std::filesystem::path& path, std::string& error);

// 工具输出共用的字节上限（与 pi 一致）。
inline constexpr std::size_t kToolOutputMaxBytes = 50 * 1024;

struct TruncatedHead {
  std::string content;
  bool truncated = false;
  std::size_t total_bytes = 0;
};

// 保留前 max_bytes 字节，按整行裁剪；首行即超限时返回空串。
[[nodiscard]] TruncatedHead truncate_head(std::string_view text,
                                          std::size_t max_bytes = kToolOutputMaxBytes);

// 与 pi 一致的尺寸文案（50.0KB / 1.2MB）。
[[nodiscard]] std::string format_size(std::size_t bytes);

// 按 UTF-8 码点截断（不切断多字节序列），截断时追加 "... [truncated]"。
[[nodiscard]] std::string truncate_chars(std::string_view text, std::size_t max_chars);

} // namespace pi::tool
