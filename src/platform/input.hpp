#pragma once

// TUI 输入等待：同时等待 stdin 与唤醒事件。
//
// POSIX：pipe + poll；Windows：Event + WaitForMultipleObjects。
// 业务侧不感知 pollfd / HANDLE。

#include "base/error.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

namespace pi::platform {

class WakeupPipe {
public:
  ~WakeupPipe();
  WakeupPipe(const WakeupPipe&) = delete;
  WakeupPipe& operator=(const WakeupPipe&) = delete;

  [[nodiscard]] static Result<std::unique_ptr<WakeupPipe>> create();

  // 可安全用于信号/控制台回调：只写入一个字节（POSIX）或 SetEvent（Windows）。
  void signal();
  void drain();

  // POSIX 为可读 fd；Windows 返回 -1，使用 wait_index()。
  [[nodiscard]] int native_fd() const noexcept { return fd_; }

  // 供 InputWait 内部使用。
  [[nodiscard]] std::uintptr_t native_handle() const noexcept { return handle_; }

private:
  WakeupPipe() = default;
  int fd_ = -1;
  std::uintptr_t handle_ = static_cast<std::uintptr_t>(-1);
};

class InputWait {
public:
  InputWait() = default;

  void set_wakeup(const WakeupPipe* wakeup) { wakeup_ = wakeup; }

  // 返回位掩码：1 = stdin 可读，2 = 唤醒事件，0 = 超时，-1 = 错误。
  [[nodiscard]] int wait(int timeout_ms);

  // 返回 nullopt = 暂无数据，0 = EOF。
  [[nodiscard]] std::optional<std::size_t> read_stdin(char* buffer, std::size_t size);

private:
  const WakeupPipe* wakeup_ = nullptr;
};

// 安装“窗口尺寸变化 / 终止”通知：写入 wakeup 并置位标志。
// POSIX：SIGWINCH/SIGTERM/SIGHUP；Windows：SetConsoleCtrlHandler（无 resize，
// TUI 通过轮询终端尺寸检测变化）。
void install_console_handlers(WakeupPipe* wakeup, std::atomic_bool* resize_pending,
                              std::atomic_bool* terminate_requested);
void restore_console_handlers();

} // namespace pi::platform
