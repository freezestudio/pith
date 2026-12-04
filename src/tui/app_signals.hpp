#pragma once

// TUI 信号处理：SIGWINCH / SIGTERM / SIGHUP → 唤醒管道 + 原子标志。
//
// 只暴露最小查询接口，避免 App 依赖全局变量。

namespace pi::platform {
class WakeupPipe;
}

namespace pi::tui::detail {

void install_signal_handlers(pi::platform::WakeupPipe* wakeup);
void restore_signal_handlers();
[[nodiscard]] bool consume_resize_pending();
[[nodiscard]] bool terminate_requested();

} // namespace pi::tui::detail
