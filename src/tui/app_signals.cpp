#include "tui/app_signals.hpp"

#include "platform/input.hpp"

#include <atomic>

namespace pi::tui::detail {

namespace {

std::atomic_bool g_resize_pending{false};
std::atomic_bool g_terminate_requested{false};

} // namespace

void install_signal_handlers(pi::platform::WakeupPipe* wakeup) {
  pi::platform::install_console_handlers(wakeup, &g_resize_pending, &g_terminate_requested);
}

void restore_signal_handlers() {
  pi::platform::restore_console_handlers();
}

bool consume_resize_pending() {
  return g_resize_pending.exchange(false, std::memory_order_relaxed);
}

bool terminate_requested() {
  return g_terminate_requested.load(std::memory_order_relaxed);
}

} // namespace pi::tui::detail
