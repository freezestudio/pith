#pragma once

// 剪贴板：优先使用平台命令（pbcopy / wl-copy / xclip / xsel），
// 可用 PITH_CLIPBOARD_CMD 覆盖（命令从 stdin 读取文本，退出码 0 表示成功）。

#include <string>
#include <string_view>

namespace pi::tui {

[[nodiscard]] bool copy_to_clipboard(std::string_view text, std::string& error);

} // namespace pi::tui
