#include "frontend/tui/app.hpp"
#include "tui/app_signals.hpp"

#include "tui/app_helpers.hpp"
#include "tui/transcript_model.hpp"

#include "config/paths.hpp"
#include "auth/auth.hpp"
#include "context/compaction.hpp"
#include "context/settings.hpp"
#include "session/export_html.hpp"
#include "tui/clipboard.hpp"
#include "tui/component.hpp"
#include "tui/external_editor.hpp"
#include "tui/terminal_image.hpp"
#include "base/image.hpp"
#include "base/utf8.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pi::tui {

using namespace detail;

int App::run() {
  auto enabled = terminal_.enable();
  if (!enabled) {
    std::fprintf(stderr, "pith: %s\n", enabled.error().message.c_str());
    return 1;
  }
  // bracketed paste：让终端把整段粘贴包裹在 200~/201~ 中，避免多行内容
  // 被逐行当作 Enter 提交。
  std::cout << "\x1b[?2004h" << std::flush;
  enable_keyboard_protocol(true);

  int pipe_fds[2] = {-1, -1};
  if (::pipe(pipe_fds) != 0) {
    std::fprintf(stderr, "pith: 创建唤醒管道失败: %s\n", std::strerror(errno));
    return 1;
  }
  wake_read_ = pipe_fds[0];
  wake_write_ = pipe_fds[1];
  const int flags = ::fcntl(wake_read_, F_GETFL, 0);
  if (flags >= 0) {
    ::fcntl(wake_read_, F_SETFL, flags | O_NONBLOCK);
  }
  install_signal_handlers(wake_write_);

  if (fullscreen_) {
    // alt-screen + 鼠标：普通跟踪（点击/滚轮）+ SGR 扩展坐标。
    std::cout << "\x1b[?1049h\x1b[2J\x1b[H\x1b[?1000h\x1b[?1002h\x1b[?1006h" << std::flush;
  }

  if (show_startup_) {
    print_startup();
  } else if (!session_note_.empty()) {
    emit_line(paint(session_note_, c_dim()));
  } else {
    emit_line(paint("Resumed  " + runtime_.session_path.filename().native(), c_dim()));
  }
  draw_footer();
  if (open_resume_picker_) {
    open_session_picker();
    draw_footer();
  } else if (!initial_prompt_.empty() || !pending_images_.empty()) {
    editor_.set_text(initial_prompt_, initial_prompt_.size());
    submit();
  }

  pollfd fds[2] = {};
  fds[0].fd = STDIN_FILENO;
  fds[0].events = POLLIN;
  fds[1].fd = wake_read_;
  fds[1].events = POLLIN;

  while (!quit_) {
    if (terminate_requested()) {
      quit_ = true;
      break;
    }

    // 单独 ESC 无法立即区分序列；短超时后按 Escape 处理。
    const int ready = ::poll(fds, 2, parser_.awaiting_escape() ? 50 : -1);
    if (ready < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (ready == 0) {
      for (const Key& key : parser_.flush_pending()) {
        handle_key(key);
        if (quit_) {
          break;
        }
      }
      continue;
    }

    if ((fds[1].revents & POLLIN) != 0) {
      char buffer[64];
      while (::read(wake_read_, buffer, sizeof(buffer)) > 0) {
      }
      if (prompt_dirty_.exchange(false, std::memory_order_relaxed) &&
          (!running_ || permission_pending_.load(std::memory_order_relaxed) ||
           plugin_ui_pending_.load(std::memory_order_relaxed) ||
           (steerable_.load(std::memory_order_relaxed) &&
            steering_active_.load(std::memory_order_relaxed)))) {
        draw_footer();
      }
    }

    if (consume_resize_pending() &&
        (!running_ || permission_pending_.load(std::memory_order_relaxed) ||
         plugin_ui_pending_.load(std::memory_order_relaxed) ||
         (steerable_.load(std::memory_order_relaxed) &&
          steering_active_.load(std::memory_order_relaxed)))) {
      draw_footer();
    }

    if ((fds[0].revents & (POLLIN | POLLHUP)) != 0) {
      char buffer[512];
      const ssize_t n = ::read(STDIN_FILENO, buffer, sizeof(buffer));
      if (n <= 0) {
        quit_ = true;
        break;
      }
      for (const Key& key : parser_.feed(std::string_view{buffer, static_cast<std::size_t>(n)})) {
        handle_key(key);
        if (quit_) {
          break;
        }
      }
    }
  }

  if (worker_.joinable()) {
    loop_.abort();
    worker_.join();
  }

  enable_keyboard_protocol(false);
  if (!fullscreen_) {
    std::lock_guard lock(io_);
    erase_footer_locked();
    if (!at_line_start_) {
      std::cout << '\n';
      at_line_start_ = true;
    }
    std::cout << "\x1b[?2004l" << std::flush;
  } else {
    if (!transcript_.images().empty()) {
      std::cout << kitty_delete_all_sequence();
      for (auto& image : transcript_.images()) {
        image.transmitted = false;
      }
    }
    std::cout << "\x1b[?1000l\x1b[?1002l\x1b[?1006l\x1b[?2004l\x1b[?25h\x1b[?1049l" << std::flush;
  }

  restore_signal_handlers();
  terminal_.restore();

  return 0;
}

} // namespace pi::tui
