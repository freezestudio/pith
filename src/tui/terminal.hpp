#pragma once

// 过渡层：TUI 现有代码仍以 pi::tui:: 名字调用，实际实现在
// src/platform/terminal.cpp。后续调用点逐步改为 pi::platform::。

#include "platform/terminal.hpp"

#include <cstddef>

namespace pi::tui {

using platform::RawMode;
using platform::stdin_is_tty;
using platform::stdout_is_tty;
using platform::terminal_height;
using platform::terminal_size;
using platform::terminal_width;

using RawTerminal = platform::RawMode;

} // namespace pi::tui
