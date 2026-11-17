#pragma once

#include "base/error.hpp"

// 终端基础：原始模式 RAII、尺寸查询、TTY 判断。

#include <termios.h>

#include <cstddef>
#include <string>

namespace pi::tui {

[[nodiscard]] bool stdin_is_tty();
[[nodiscard]] bool stdout_is_tty();

// 当前终端列数；非 TTY 或查询失败时返回 80。
[[nodiscard]] std::size_t terminal_width();

// 当前终端行数；非 TTY 或查询失败时返回 24。
[[nodiscard]] std::size_t terminal_height();

class RawTerminal {
public:
  RawTerminal() = default;
  ~RawTerminal();

  RawTerminal(const RawTerminal&) = delete;
  RawTerminal& operator=(const RawTerminal&) = delete;

  Result<void> enable();
  void restore();

private:
  termios saved_{};
  bool active_ = false;
};

} // namespace pi::tui
