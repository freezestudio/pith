#pragma once

// 剪贴板：优先使用平台命令（pbcopy / wl-copy / xclip / xsel），
// 可用 PITH_CLIPBOARD_CMD 覆盖（命令从 stdin 读取文本，退出码 0 表示成功）。
// 读取支持 PITH_CLIPBOARD_TEXT_CMD / PITH_CLIPBOARD_IMAGE_CMD（从 stdout 读数据）。

#include "base/error.hpp"

#include <string>
#include <string_view>

namespace pi::tui {

[[nodiscard]] Result<void> copy_to_clipboard(std::string_view text);

struct ClipboardImage {
  std::string mime;
  std::string bytes;
};

// 读取剪贴板纯文本。
[[nodiscard]] Result<std::string> read_clipboard_text();

// 读取剪贴板图片（PNG/JPEG/GIF/WebP）。
[[nodiscard]] Result<ClipboardImage> read_clipboard_image();

} // namespace pi::tui
