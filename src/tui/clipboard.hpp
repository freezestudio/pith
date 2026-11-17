#pragma once

// 剪贴板：优先使用平台命令（pbcopy / wl-copy / xclip / xsel），
// 可用 PITH_CLIPBOARD_CMD 覆盖（命令从 stdin 读取文本，退出码 0 表示成功）。
// 读取支持 PITH_CLIPBOARD_TEXT_CMD / PITH_CLIPBOARD_IMAGE_CMD（从 stdout 读数据）。

#include <optional>
#include <string>
#include <string_view>

namespace pi::tui {

[[nodiscard]] bool copy_to_clipboard(std::string_view text, std::string& error);

struct ClipboardImage {
  std::string mime;
  std::string bytes;
};

// 读取剪贴板纯文本；失败返回 nullopt。
[[nodiscard]] std::optional<std::string> read_clipboard_text(std::string& error);

// 读取剪贴板图片（PNG/JPEG/GIF/WebP）；失败返回 nullopt。
[[nodiscard]] std::optional<ClipboardImage> read_clipboard_image(std::string& error);

} // namespace pi::tui
