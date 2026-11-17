#include "tui/app_signals.hpp"

#include <csignal>
#include <atomic>
#include <unistd.h>

namespace pi::tui::detail {

namespace {

std::atomic_bool g_resize_pending{false};
std::atomic_bool g_terminate_requested{false};
int g_wake_fd = -1;

void wake_from_signal() {
  if (g_wake_fd >= 0) {
    const char byte = 1;
    const ssize_t ignored = ::write(g_wake_fd, &byte, 1);
    (void)ignored;
  }
}

void on_sigwinch(int) {
  g_resize_pending.store(true, std::memory_order_relaxed);
  wake_from_signal();
}

void on_terminate(int) {
  g_terminate_requested.store(true, std::memory_order_relaxed);
  wake_from_signal();
}

} // namespace

void install_signal_handlers(int wake_fd) {
  g_wake_fd = wake_fd;
  g_resize_pending.store(false);
  g_terminate_requested.store(false);
  std::signal(SIGWINCH, on_sigwinch);
  std::signal(SIGTERM, on_terminate);
  std::signal(SIGHUP, on_terminate);
}

void restore_signal_handlers() {
  g_wake_fd = -1;
  std::signal(SIGWINCH, SIG_DFL);
  std::signal(SIGTERM, SIG_DFL);
  std::signal(SIGHUP, SIG_DFL);
}

bool consume_resize_pending() {
  return g_resize_pending.exchange(false, std::memory_order_relaxed);
}

bool terminate_requested() {
  return g_terminate_requested.load(std::memory_order_relaxed);
}

} // namespace pi::tui::detail
