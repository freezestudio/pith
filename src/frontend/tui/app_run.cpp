#include "frontend/tui/app.hpp"
#include "base/fs.hpp"
#include "platform/input.hpp"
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

  auto wake = pi::platform::WakeupPipe::create();
  if (!wake) {
    std::fprintf(stderr, "pith: %s\n", wake.error().message.c_str());
    return 1;
  }
  wakeup_ = std::move(*wake);
  input_wait_ = std::make_unique<pi::platform::InputWait>();
  input_wait_->set_wakeup(wakeup_.get());
  install_signal_handlers(wakeup_.get());

  if (fullscreen_) {
    // alt-screen + 鼠标：普通跟踪（点击/滚轮）+ SGR 扩展坐标。
    std::cout << "\x1b[?1049h\x1b[2J\x1b[H\x1b[?1000h\x1b[?1002h\x1b[?1006h" << std::flush;
  }

  // OSC 7501/7577：终端支持时才发送。新会话无消息时 update 会清理 resume 记录。
  report_status("idle");
  update_resume_command();

  if (show_startup_) {
    print_startup();
  } else if (!session_note_.empty()) {
    emit_line(paint(session_note_, c_dim()));
  } else {
    emit_line(paint("Resumed  " + pi::fs::to_utf8(runtime_.session_path.filename()), c_dim()));
  }
  draw_footer();
  if (open_resume_picker_) {
    open_session_picker();
    draw_footer();
  } else if (!initial_prompt_.empty() || !pending_images_.empty()) {
    editor_.set_text(initial_prompt_, initial_prompt_.size());
    submit();
  }

  auto last_size = terminal_size();
  // Windows 没有 SIGWINCH：用 250ms 轮询比较尺寸；POSIX 的 SIGWINCH 会
  // 通过 wakeup 立即打断等待，两者共用同一段重绘逻辑。
  const auto refresh_size = [&] {
    const auto size = terminal_size();
    if (size.columns == last_size.columns && size.rows == last_size.rows) {
      return;
    }
    last_size = size;
    draw_footer();
  };

  while (!quit_) {
    if (terminate_requested()) {
      quit_ = true;
      break;
    }

    // 单独 ESC 无法立即区分序列；短超时后按 Escape 处理。
    const int timeout = parser_.awaiting_escape() ? 50 : 250;
    const int ready = input_wait_->wait(timeout);
    if (ready < 0) {
      break;
    }
    refresh_size();
    if (ready == 0) {
      for (const Key& key : parser_.flush_pending()) {
        handle_key(key);
        if (quit_) {
          break;
        }
      }
      continue;
    }

    if ((ready & 2) != 0) {
      wakeup_->drain();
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

    if ((ready & 1) != 0) {
      char buffer[512];
      const auto read = input_wait_->read_stdin(buffer, sizeof(buffer));
      if (!read.has_value() || *read == 0) {
        quit_ = true;
        break;
      }
      for (const Key& key : parser_.feed(std::string_view{buffer, *read})) {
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
  if (!terminate_requested()) {
    // 用户主动退出：终端不需要再恢复这个会话。信号退出则保留记录。
    clear_terminal_records();
  }
  terminal_.restore();

  return 0;
}

} // namespace pi::tui
