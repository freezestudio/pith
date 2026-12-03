#pragma once

// 终端基础能力的平台边界：TTY 判断、尺寸查询、原始模式 RAII。
//
// POSIX 用 termios/ioctl；Windows 用 SetConsoleMode + VT 输入输出
// （最低基线 Windows 10 1809）。

#include "base/error.hpp"

#include <cstddef>
#include <memory>

namespace pi::platform {

struct TerminalSize {
  std::size_t columns = 80;
  std::size_t rows = 24;
};

[[nodiscard]] bool stdin_is_tty();
[[nodiscard]] bool stdout_is_tty();

// 查询失败时返回默认 80x24。
[[nodiscard]] TerminalSize terminal_size();
[[nodiscard]] std::size_t terminal_width();
[[nodiscard]] std::size_t terminal_height();

class RawMode {
public:
  RawMode();
  ~RawMode();

  RawMode(const RawMode&) = delete;
  RawMode& operator=(const RawMode&) = delete;
  RawMode(RawMode&&) noexcept;
  RawMode& operator=(RawMode&&) noexcept;

  Result<void> enable();
  void restore();

private:
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace pi::platform
