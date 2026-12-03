#include "platform/terminal.hpp"

#include <cerrno>
#include <cstring>
#include <string>
#include <utility>

#if defined(_WIN32)
#include <windows.h>

#include <cstdio>
#include <io.h>
#else
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace pi::platform {

#if defined(_WIN32)

struct RawMode::State {
  DWORD saved_input = 0;
  DWORD saved_output = 0;
  bool input_changed = false;
  bool output_changed = false;
  bool active = false;
};

RawMode::RawMode() : state_(std::make_unique<State>()) {}
RawMode::~RawMode() { restore(); }
RawMode::RawMode(RawMode&&) noexcept = default;
RawMode& RawMode::operator=(RawMode&&) noexcept = default;

bool stdin_is_tty() { return ::_isatty(::_fileno(stdin)) == 1; }
bool stdout_is_tty() { return ::_isatty(::_fileno(stdout)) == 1; }

TerminalSize terminal_size() {
  TerminalSize size;
  const HANDLE out = ::GetStdHandle(STD_OUTPUT_HANDLE);
  CONSOLE_SCREEN_BUFFER_INFO info{};
  if (out != INVALID_HANDLE_VALUE && ::GetConsoleScreenBufferInfo(out, &info) != 0) {
    const int columns = static_cast<int>(info.srWindow.Right) -
                        static_cast<int>(info.srWindow.Left) + 1;
    const int rows = static_cast<int>(info.srWindow.Bottom) -
                     static_cast<int>(info.srWindow.Top) + 1;
    if (columns > 0) {
      size.columns = static_cast<std::size_t>(columns);
    }
    if (rows > 0) {
      size.rows = static_cast<std::size_t>(rows);
    }
  }
  return size;
}

Result<void> RawMode::enable() {
  if (state_->active) {
    return {};
  }
  const HANDLE input = ::GetStdHandle(STD_INPUT_HANDLE);
  const HANDLE output = ::GetStdHandle(STD_OUTPUT_HANDLE);
  if (input == INVALID_HANDLE_VALUE || !::GetConsoleMode(input, &state_->saved_input)) {
    return fail("读取控制台输入模式失败");
  }
  DWORD raw = state_->saved_input;
  raw &= static_cast<DWORD>(~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT | ENABLE_PROCESSED_INPUT |
                              ENABLE_QUICK_EDIT_MODE));
  raw |= ENABLE_EXTENDED_FLAGS | ENABLE_VIRTUAL_TERMINAL_INPUT;
  if (!::SetConsoleMode(input, raw)) {
    return fail("进入原始模式失败");
  }
  state_->input_changed = true;

  if (output != INVALID_HANDLE_VALUE && ::GetConsoleMode(output, &state_->saved_output)) {
    if (::SetConsoleMode(
            output, state_->saved_output | ENABLE_VIRTUAL_TERMINAL_PROCESSING |
                        DISABLE_NEWLINE_AUTO_RETURN) != 0) {
      state_->output_changed = true;
    }
  }
  state_->active = true;
  return {};
}

void RawMode::restore() {
  if (!state_->active) {
    return;
  }
  if (state_->input_changed) {
    ::SetConsoleMode(::GetStdHandle(STD_INPUT_HANDLE), state_->saved_input);
  }
  if (state_->output_changed) {
    ::SetConsoleMode(::GetStdHandle(STD_OUTPUT_HANDLE), state_->saved_output);
  }
  state_->active = false;
}

#else

struct RawMode::State {
  termios saved{};
  bool active = false;
};

RawMode::RawMode() : state_(std::make_unique<State>()) {}
RawMode::~RawMode() { restore(); }
RawMode::RawMode(RawMode&&) noexcept = default;
RawMode& RawMode::operator=(RawMode&&) noexcept = default;

bool stdin_is_tty() { return ::isatty(STDIN_FILENO) == 1; }
bool stdout_is_tty() { return ::isatty(STDOUT_FILENO) == 1; }

TerminalSize terminal_size() {
  TerminalSize size;
  winsize raw{};
  if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &raw) == 0 && raw.ws_col > 0 && raw.ws_row > 0) {
    size.columns = raw.ws_col;
    size.rows = raw.ws_row;
  }
  return size;
}

Result<void> RawMode::enable() {
  if (state_->active) {
    return {};
  }
  if (::tcgetattr(STDIN_FILENO, &state_->saved) != 0) {
    return fail(std::string{"读取终端设置失败: "} + std::strerror(errno));
  }

  termios raw = state_->saved;
  raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO | ISIG | IEXTEN));
  raw.c_iflag &= static_cast<tcflag_t>(~(IXON | ICRNL | BRKINT | INPCK | ISTRIP));
  raw.c_cflag |= CS8;
  raw.c_cc[VMIN] = 1;
  raw.c_cc[VTIME] = 0;

  if (::tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
    return fail(std::string{"进入原始模式失败: "} + std::strerror(errno));
  }
  state_->active = true;
  return {};
}

void RawMode::restore() {
  if (!state_->active) {
    return;
  }
  ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &state_->saved);
  state_->active = false;
}

#endif

std::size_t terminal_width() { return terminal_size().columns; }
std::size_t terminal_height() { return terminal_size().rows; }

} // namespace pi::platform
