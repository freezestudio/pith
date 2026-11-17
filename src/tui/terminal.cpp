#include "tui/terminal.hpp"

#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace pi::tui {

bool stdin_is_tty() {
  return ::isatty(STDIN_FILENO) == 1;
}

bool stdout_is_tty() {
  return ::isatty(STDOUT_FILENO) == 1;
}

std::size_t terminal_width() {
  winsize size{};
  if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0) {
    return size.ws_col;
  }
  return 80;
}

std::size_t terminal_height() {
  winsize size{};
  if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_row > 0) {
    return size.ws_row;
  }
  return 24;
}

RawTerminal::~RawTerminal() {
  restore();
}

Result<void> RawTerminal::enable() {
  if (active_) {
    return {};
  }
  if (::tcgetattr(STDIN_FILENO, &saved_) != 0) {
    return fail(std::string{"读取终端设置失败: "} + std::strerror(errno));
  }

  termios raw = saved_;
  raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO | ISIG | IEXTEN));
  raw.c_iflag &= static_cast<tcflag_t>(~(IXON | ICRNL | BRKINT | INPCK | ISTRIP));
  raw.c_cflag |= CS8;
  raw.c_cc[VMIN] = 1;
  raw.c_cc[VTIME] = 0;

  if (::tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
    return fail(std::string{"进入原始模式失败: "} + std::strerror(errno));
  }
  active_ = true;
  return {};
}

void RawTerminal::restore() {
  if (!active_) {
    return;
  }
  ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved_);
  active_ = false;
}

} // namespace pi::tui
