#include "platform/input.hpp"

#include <string>

#if defined(_WIN32)
#include <windows.h>

#include <cstdio>
#include <io.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#endif

namespace pi::platform {

#if defined(_WIN32)

WakeupPipe::~WakeupPipe() {
  if (handle_ != static_cast<std::uintptr_t>(-1)) {
    ::CloseHandle(reinterpret_cast<HANDLE>(handle_));
  }
}

Result<std::unique_ptr<WakeupPipe>> WakeupPipe::create() {
  HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (event == nullptr) {
    return fail("创建唤醒事件失败: " + std::to_string(::GetLastError()));
  }
  auto pipe = std::unique_ptr<WakeupPipe>(new WakeupPipe());
  pipe->handle_ = reinterpret_cast<std::uintptr_t>(event);
  return pipe;
}

void WakeupPipe::signal() {
  if (handle_ != static_cast<std::uintptr_t>(-1)) {
    ::SetEvent(reinterpret_cast<HANDLE>(handle_));
  }
}

void WakeupPipe::drain() {
  if (handle_ != static_cast<std::uintptr_t>(-1)) {
    ::ResetEvent(reinterpret_cast<HANDLE>(handle_));
  }
}

int InputWait::wait(int timeout_ms) {
  HANDLE handles[2] = {::GetStdHandle(STD_INPUT_HANDLE), nullptr};
  DWORD count = 1;
  HANDLE wake = wakeup_ != nullptr ? reinterpret_cast<HANDLE>(wakeup_->native_handle()) : nullptr;
  if (wake != nullptr) {
    handles[1] = wake;
    count = 2;
  }
  const DWORD timeout = timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms);
  const DWORD result = ::WaitForMultipleObjects(count, handles, FALSE, timeout);
  if (result == WAIT_TIMEOUT) {
    return 0;
  }
  if (result == WAIT_FAILED) {
    return -1;
  }
  const DWORD index = result - WAIT_OBJECT_0;
  int mask = 0;
  if (index == 0) {
    mask |= 1;
  }
  if (index == 1) {
    mask |= 2;
  }
  return mask;
}

std::optional<std::size_t> InputWait::read_stdin(char* buffer, std::size_t size) {
  if (size == 0) {
    return std::size_t{0};
  }
  const HANDLE input = ::GetStdHandle(STD_INPUT_HANDLE);
  DWORD read = 0;
  if (::ReadFile(input, buffer, static_cast<DWORD>(size), &read, nullptr) == 0) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_BROKEN_PIPE || error == ERROR_HANDLE_EOF) {
      return std::size_t{0};
    }
    return std::nullopt;
  }
  return static_cast<std::size_t>(read);
}

namespace {

WakeupPipe* g_wakeup = nullptr;
std::atomic_bool* g_terminate = nullptr;

BOOL WINAPI console_handler(DWORD event) {
  switch (event) {
  case CTRL_C_EVENT:
  case CTRL_BREAK_EVENT:
  case CTRL_CLOSE_EVENT:
  case CTRL_LOGOFF_EVENT:
  case CTRL_SHUTDOWN_EVENT:
    if (g_terminate != nullptr) {
      g_terminate->store(true, std::memory_order_relaxed);
    }
    if (g_wakeup != nullptr) {
      g_wakeup->signal();
    }
    return TRUE;
  default:
    return FALSE;
  }
}

} // namespace

void install_console_handlers(WakeupPipe* wakeup, std::atomic_bool* resize_pending,
                              std::atomic_bool* terminate_requested) {
  g_wakeup = wakeup;
  g_terminate = terminate_requested;
  if (resize_pending != nullptr) {
    resize_pending->store(false, std::memory_order_relaxed);
  }
  if (terminate_requested != nullptr) {
    terminate_requested->store(false, std::memory_order_relaxed);
  }
  ::SetConsoleCtrlHandler(console_handler, TRUE);
}

void restore_console_handlers() {
  ::SetConsoleCtrlHandler(console_handler, FALSE);
  g_wakeup = nullptr;
  g_terminate = nullptr;
}

#else

WakeupPipe::~WakeupPipe() {
  if (fd_ >= 0) {
    ::close(fd_);
  }
  if (handle_ != static_cast<std::uintptr_t>(-1)) {
    ::close(static_cast<int>(handle_));
  }
}

Result<std::unique_ptr<WakeupPipe>> WakeupPipe::create() {
  int fds[2] = {-1, -1};
  if (::pipe(fds) != 0) {
    return fail("创建唤醒管道失败");
  }
  for (int fd : fds) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
      (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
  }
  auto pipe = std::unique_ptr<WakeupPipe>(new WakeupPipe());
  pipe->fd_ = fds[0];
  // 写端与读端同生命周期；这里复用 fd_ 管读，写用 native_handle 存。
  pipe->handle_ = static_cast<std::uintptr_t>(fds[1]);
  return pipe;
}

void WakeupPipe::signal() {
  if (handle_ != static_cast<std::uintptr_t>(-1)) {
    const char byte = 1;
    const ssize_t ignored = ::write(static_cast<int>(handle_), &byte, 1);
    (void)ignored;
  }
}

void WakeupPipe::drain() {
  if (fd_ < 0) {
    return;
  }
  char buffer[64];
  while (::read(fd_, buffer, sizeof(buffer)) > 0) {
  }
}

int InputWait::wait(int timeout_ms) {
  pollfd fds[2] = {{STDIN_FILENO, POLLIN, 0}, {-1, POLLIN, 0}};
  nfds_t count = 1;
  if (wakeup_ != nullptr && wakeup_->native_fd() >= 0) {
    fds[1].fd = wakeup_->native_fd();
    count = 2;
  }
  const int ready = ::poll(fds, count, timeout_ms);
  if (ready == 0) {
    return 0;
  }
  if (ready < 0) {
    return errno == EINTR ? 0 : -1;
  }
  int mask = 0;
  if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
    mask |= 1;
  }
  if (count == 2 && (fds[1].revents & POLLIN) != 0) {
    mask |= 2;
  }
  return mask;
}

std::optional<std::size_t> InputWait::read_stdin(char* buffer, std::size_t size) {
  const ssize_t n = ::read(STDIN_FILENO, buffer, size);
  if (n >= 0) {
    return static_cast<std::size_t>(n);
  }
  if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
    return std::nullopt;
  }
  return std::size_t{0};
}

namespace {

WakeupPipe* g_wakeup = nullptr;
std::atomic_bool* g_resize = nullptr;
std::atomic_bool* g_terminate = nullptr;

void notify_resize(int) {
  if (g_resize != nullptr) {
    g_resize->store(true, std::memory_order_relaxed);
  }
  if (g_wakeup != nullptr) {
    g_wakeup->signal();
  }
}

void notify_terminate(int) {
  if (g_terminate != nullptr) {
    g_terminate->store(true, std::memory_order_relaxed);
  }
  if (g_wakeup != nullptr) {
    g_wakeup->signal();
  }
}

} // namespace

void install_console_handlers(WakeupPipe* wakeup, std::atomic_bool* resize_pending,
                              std::atomic_bool* terminate_requested) {
  g_wakeup = wakeup;
  g_resize = resize_pending;
  g_terminate = terminate_requested;
  if (resize_pending != nullptr) {
    resize_pending->store(false, std::memory_order_relaxed);
  }
  if (terminate_requested != nullptr) {
    terminate_requested->store(false, std::memory_order_relaxed);
  }
  std::signal(SIGWINCH, notify_resize);
  std::signal(SIGTERM, notify_terminate);
  std::signal(SIGHUP, notify_terminate);
}

void restore_console_handlers() {
  std::signal(SIGWINCH, SIG_DFL);
  std::signal(SIGTERM, SIG_DFL);
  std::signal(SIGHUP, SIG_DFL);
  g_wakeup = nullptr;
  g_resize = nullptr;
  g_terminate = nullptr;
}

#endif

} // namespace pi::platform
