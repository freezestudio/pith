#pragma once

// 剪贴板：Windows 走 Win32 剪贴板；POSIX 走 pbcopy/xclip/wl-copy。
// PITH_CLIPBOARD_* 覆盖命令仍保留给测试与特殊环境。

#include "base/error.hpp"

#include <string>
#include <string_view>

namespace pi::platform {

[[nodiscard]] Result<std::string> read_clipboard_text();
[[nodiscard]] Result<std::string> read_clipboard_image_bytes();
[[nodiscard]] Result<void> write_clipboard_text(std::string_view text);

} // namespace pi::platform
