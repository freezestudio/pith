#include "tui/app.hpp"
#include "tui/app_helpers.hpp"

#include "tui/app_helpers.hpp"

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

void App::handle_idle_key(const Key& key) {
  using Kind = Key::Kind;
  const auto match = [this, &key](std::string_view action) {
    return keybindings_.matches(action, key);
  };

  if (login_picker_.active) {
    if (login_picker_.entering_key) {
      if (match("tui.select.confirm")) {
        save_login_key();
      } else if (match("tui.select.cancel")) {
        login_picker_.entering_key = false;
        login_picker_.key.clear();
        draw_footer();
      } else if (key.kind == Kind::Char &&
                 (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
        login_picker_.key += key.text;
        draw_footer();
      } else if (key.kind == Kind::Backspace) {
        if (!login_picker_.key.empty()) {
          const std::size_t prev =
              pi::utf8::prev_codepoint(login_picker_.key, login_picker_.key.size());
          login_picker_.key.erase(prev);
        }
        draw_footer();
      }
      return;
    }
    if (match("tui.select.up")) {
      move_login(-1);
      draw_footer();
    } else if (match("tui.select.down")) {
      move_login(1);
      draw_footer();
    } else if (match("tui.select.confirm")) {
      begin_login_key();
      draw_footer();
    } else if (match("tui.select.cancel")) {
      login_picker_.active = false;
      draw_footer();
    }
    return;
  }

  if (scoped_models_picker_.active) {
    const std::string id = Keybindings::key_id(key);
    if (match("tui.select.up")) {
      move_scoped_models(-1);
      draw_footer();
    } else if (match("tui.select.down")) {
      move_scoped_models(1);
      draw_footer();
    } else if (match("tui.select.confirm") || (key.kind == Kind::Char && key.text == " ")) {
      toggle_scoped_model();
      draw_footer();
    } else if (id == "ctrl+a") {
      for (auto& item : scoped_models_picker_.items) {
        item.enabled = true;
      }
      draw_footer();
    } else if (id == "ctrl+x") {
      for (auto& item : scoped_models_picker_.items) {
        item.enabled = false;
      }
      draw_footer();
    } else if (id == "ctrl+s") {
      save_scoped_models();
    } else if (match("tui.select.cancel")) {
      scoped_models_picker_.active = false;
      draw_footer();
    }
    return;
  }

  if (settings_picker_.active) {
    if (match("tui.select.up")) {
      move_settings(-1);
      draw_footer();
    } else if (match("tui.select.down")) {
      move_settings(1);
      draw_footer();
    } else if (match("tui.select.confirm") || key.kind == Kind::Right) {
      apply_setting(true);
    } else if (key.kind == Kind::Left) {
      apply_setting(false);
    } else if (match("tui.select.cancel")) {
      settings_picker_.active = false;
      draw_footer();
    }
    return;
  }

  if (tree_picker_.active) {
    const std::string key_id = Keybindings::key_id(key);
    if (tree_picker_.labeling) {
      if (match("tui.select.confirm")) {
        commit_tree_label();
      } else if (match("tui.select.cancel")) {
        tree_picker_.labeling = false;
        tree_picker_.label_buffer.clear();
        tree_picker_.label_target.clear();
        draw_footer();
      } else if (key.kind == Kind::Char &&
                 (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
        tree_picker_.label_buffer += key.text;
        draw_footer();
      } else if (key.kind == Kind::Backspace) {
        if (!tree_picker_.label_buffer.empty()) {
          const std::size_t prev = pi::utf8::prev_codepoint(
              tree_picker_.label_buffer, tree_picker_.label_buffer.size());
          tree_picker_.label_buffer.erase(prev);
        }
        draw_footer();
      }
      return;
    }
    if (match("tui.select.up")) {
      move_tree_picker(-1);
      draw_footer();
    } else if (match("tui.select.down")) {
      move_tree_picker(1);
      draw_footer();
    } else if (match("tui.select.confirm")) {
      apply_tree_picker(true);
    } else if (match("tui.input.tab")) {
      apply_tree_picker(false);
    } else if (match("tui.select.cancel")) {
      tree_picker_.active = false;
      draw_footer();
    } else if (key_id == "ctrl+left") {
      if (tree_picker_.selected < tree_picker_.items.size()) {
        const std::string id = tree_picker_.items[tree_picker_.selected].id;
        for (const auto& item : tree_picker_.all_items) {
          if (item.id == id && item.has_children) {
            tree_picker_.collapsed.insert(id);
            rebuild_tree_visible();
            break;
          }
        }
      }
      draw_footer();
    } else if (key_id == "ctrl+right") {
      if (tree_picker_.selected < tree_picker_.items.size()) {
        tree_picker_.collapsed.erase(tree_picker_.items[tree_picker_.selected].id);
        rebuild_tree_visible();
      }
      draw_footer();
    } else if (key_id == "ctrl+d" || key_id == "ctrl+a" || key_id == "ctrl+t" ||
               key_id == "ctrl+u" || key_id == "ctrl+l") {
      if (key_id == "ctrl+t") {
        tree_picker_.filter = TreePicker::Filter::NoTools;
      } else if (key_id == "ctrl+u") {
        tree_picker_.filter = TreePicker::Filter::UserOnly;
      } else if (key_id == "ctrl+l") {
        tree_picker_.filter = TreePicker::Filter::LabeledOnly;
      } else {
        tree_picker_.filter = TreePicker::Filter::All;
      }
      update_tree_filter();
      draw_footer();
    } else if (key_id == "alt+t") {
      tree_picker_.show_label_time = !tree_picker_.show_label_time;
      draw_footer();
    } else if (key_id == "shift+l" || key_id == "alt+l") {
      if (tree_picker_.selected < tree_picker_.items.size()) {
        const std::string id = tree_picker_.items[tree_picker_.selected].id;
        tree_picker_.label_target = id;
        const auto found = tree_picker_.labels.find(id);
        tree_picker_.label_buffer =
            found == tree_picker_.labels.end() ? std::string{} : found->second;
        tree_picker_.labeling = true;
      }
      draw_footer();
    } else if (key.kind == Kind::Char &&
               (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
      tree_picker_.query += key.text;
      update_tree_filter();
      draw_footer();
    } else if (key.kind == Kind::Backspace) {
      if (!tree_picker_.query.empty()) {
        const std::size_t prev =
            pi::utf8::prev_codepoint(tree_picker_.query, tree_picker_.query.size());
        tree_picker_.query.erase(prev);
        update_tree_filter();
      }
      draw_footer();
    }
    return;
  }

  if (session_picker_.active) {
    const std::string key_id = Keybindings::key_id(key);
    if (session_picker_.renaming) {
      if (match("tui.select.confirm")) {
        commit_session_rename();
      } else if (match("tui.select.cancel")) {
        session_picker_.renaming = false;
        session_picker_.rename_buffer.clear();
        draw_footer();
      } else if (key.kind == Kind::Char &&
                 (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
        session_picker_.rename_buffer += key.text;
        draw_footer();
      } else if (key.kind == Kind::Backspace) {
        if (!session_picker_.rename_buffer.empty()) {
          const std::size_t prev = pi::utf8::prev_codepoint(
              session_picker_.rename_buffer, session_picker_.rename_buffer.size());
          session_picker_.rename_buffer.erase(prev);
        }
        draw_footer();
      }
      return;
    }

    if (key_id != "ctrl+d") {
      session_picker_.pending_delete.clear();
    }
    if (match("tui.select.up")) {
      move_session_picker(-1);
      draw_footer();
    } else if (match("tui.select.down")) {
      move_session_picker(1);
      draw_footer();
    } else if (match("tui.select.confirm")) {
      apply_session_picker();
    } else if (match("tui.select.cancel")) {
      session_picker_.active = false;
      draw_footer();
    } else if (key_id == "ctrl+r") {
      if (!session_picker_.items.empty()) {
        session_picker_.renaming = true;
        session_picker_.rename_buffer =
            session_picker_.items[session_picker_.selected].name;
      }
      draw_footer();
    } else if (key_id == "ctrl+d") {
      delete_selected_session();
    } else if (key_id == "ctrl+s") {
      session_picker_.sort_by_name = !session_picker_.sort_by_name;
      update_session_filter();
      draw_footer();
    } else if (key_id == "ctrl+p") {
      session_picker_.show_path = !session_picker_.show_path;
      draw_footer();
    } else if (key.kind == Kind::Char &&
               (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
      session_picker_.query += key.text;
      update_session_filter();
      draw_footer();
    } else if (key.kind == Kind::Backspace) {
      if (!session_picker_.query.empty()) {
        const std::size_t prev =
            pi::utf8::prev_codepoint(session_picker_.query, session_picker_.query.size());
        session_picker_.query.erase(prev);
        update_session_filter();
      }
      draw_footer();
    }
    return;
  }

  if (model_picker_.active) {
    if (match("tui.select.up")) {
      move_model_picker(-1);
      draw_footer();
    } else if (match("tui.select.down")) {
      move_model_picker(1);
      draw_footer();
    } else if (match("tui.select.confirm")) {
      apply_model_picker();
    } else if (match("tui.select.cancel")) {
      model_picker_.active = false;
      draw_footer();
    } else if (key.kind == Kind::Char &&
               (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
      model_picker_.query += key.text;
      update_model_filter();
      draw_footer();
    } else if (key.kind == Kind::Backspace || match("tui.editor.deleteCharBackward")) {
      if (!model_picker_.query.empty()) {
        const std::size_t prev =
            pi::utf8::prev_codepoint(model_picker_.query, model_picker_.query.size());
        model_picker_.query.erase(prev);
        update_model_filter();
      }
      draw_footer();
    }
    return;
  }

  if (key.kind == Kind::Paste) {
    if (handle_dropped_paths(key.text)) {
      return;
    }
    editor_.insert_paste(key.text);
    refresh_completion();
    draw_footer();
    return;
  }

  if (!completion_.items.empty()) {
    if (match("tui.select.up")) {
      move_completion(-1);
      draw_footer();
      return;
    }
    if (match("tui.select.down")) {
      move_completion(1);
      draw_footer();
      return;
    }
    if (match("tui.input.tab")) {
      apply_selected_completion();
      draw_footer();
      return;
    }
    if (match("tui.select.cancel")) {
      completion_ = CompletionState{};
      draw_footer();
      return;
    }
    if (match("tui.select.confirm")) {
      const CompletionItem item = completion_.items[completion_.selected];
      const bool command = !item.is_directory && !item.value.empty() && item.value.front() == '/';
      apply_selected_completion();
      if (command) {
        submit();
        return;
      }
      draw_footer();
      return;
    }
  }

  if (match("app.search") && editor_.empty()) {
    if (fullscreen_) {
      open_search("");
    }
    return;
  }

  // 无 Ctrl/Alt/Meta 的 Char 才作为文本插入；Shift+字符仍插入（大小写在 text 中）。
  if (key.kind == Kind::Char &&
      (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
    editor_.insert(key.text);
    refresh_completion();
    draw_footer();
    return;
  }

  if (match("tui.input.newLine")) {
    editor_.insert("\n");
    refresh_completion();
    draw_footer();
    return;
  }

  if (match("app.message.followUp")) {
    // 空闲时与 Enter 相同；运行中由 handle_steering_key 处理。
    submit();
    return;
  }

  if (match("tui.input.submit")) {
    submit();
    return;
  }

  bool redraw = true;
  if (match("app.exit")) {
    if (editor_.empty()) {
      quit_ = true;
      return;
    }
    editor_.delete_forward();
  } else if (match("app.clear")) {
    handle_ctrl_c();
    return;
  } else if (match("app.interrupt")) {
    completion_ = CompletionState{};
    if (editor_.empty()) {
      const auto now = std::chrono::steady_clock::now();
      if (last_escape_valid_ && now - last_escape_ < std::chrono::milliseconds(500)) {
        last_escape_valid_ = false;
        open_tree_picker();
        draw_footer();
        return;
      }
      last_escape_ = now;
      last_escape_valid_ = true;
    } else {
      last_escape_valid_ = false;
    }
  } else if (match("app.suspend")) {
    suspend();
    return;
  } else if (match("app.clipboard.pasteImage")) {
    paste_clipboard();
    return;
  } else if (match("app.model.select")) {
    open_model_picker();
    draw_footer();
    return;
  } else if (match("app.thinking.cycle")) {
    cycle_thinking(1);
  } else if (match("app.thinking.toggle")) {
    toggle_thinking();
    return;
  } else if (match("app.message.dequeue")) {
    dequeue_queued();
    return;
  } else if (match("app.editor.external")) {
    open_external_editor();
    return;
  } else if (match("app.message.copy")) {
    copy_last_message();
    return;
  } else if (match("app.tools.expand")) {
    toggle_tool_output();
    return;
  } else if (match("tui.editor.deleteCharBackward")) {
    editor_.backspace();
  } else if (match("tui.editor.deleteCharForward")) {
    editor_.delete_forward();
  } else if (match("tui.editor.cursorLeft")) {
    editor_.move_left();
  } else if (match("tui.editor.cursorRight")) {
    editor_.move_right();
  } else if (match("tui.editor.cursorWordLeft")) {
    editor_.move_word_left();
  } else if (match("tui.editor.cursorWordRight")) {
    editor_.move_word_right();
  } else if (match("tui.editor.historyPrevious") || match("tui.editor.cursorUp")) {
    if (!editor_.move_up() && !editor_.history_prev()) {
      return;
    }
  } else if (match("tui.editor.historyNext") || match("tui.editor.cursorDown")) {
    if (!editor_.move_down() && !editor_.history_next()) {
      return;
    }
  } else if (match("tui.editor.cursorLineStart")) {
    editor_.move_home();
  } else if (match("tui.editor.cursorLineEnd")) {
    editor_.move_end();
  } else if (match("tui.editor.deleteWordBackward")) {
    editor_.delete_word_backward();
  } else if (match("tui.editor.deleteWordForward")) {
    editor_.delete_word_forward();
  } else if (match("tui.editor.deleteToLineStart")) {
    editor_.delete_to_start();
  } else if (match("tui.editor.deleteToLineEnd")) {
    editor_.delete_to_end();
  } else if (match("tui.editor.undo")) {
    editor_.undo();
  } else if (match("tui.editor.yank")) {
    editor_.yank();
  } else if (match("tui.editor.yankPop")) {
    editor_.yank_pop();
  } else if (match("tui.editor.pageUp")) {
    if (fullscreen_) {
      scroll_fullscreen(static_cast<int>(std::max<std::size_t>(1, terminal_height())));
      render_fullscreen();
    }
  } else if (match("tui.editor.pageDown")) {
    if (fullscreen_) {
      scroll_fullscreen(-static_cast<int>(std::max<std::size_t>(1, terminal_height())));
      render_fullscreen();
    }
  } else if (match("tui.altScreen.top")) {
    if (fullscreen_) {
      transcript_.scroll_offset() = transcript_.lines().size();
      render_fullscreen();
    }
  } else if (match("tui.altScreen.bottom")) {
    if (fullscreen_) {
      transcript_.scroll_offset() = 0;
      render_fullscreen();
    }
  } else if (match("tui.altScreen.lineUp")) {
    if (fullscreen_) {
      scroll_fullscreen(3);
      render_fullscreen();
    }
  } else if (match("tui.altScreen.lineDown")) {
    if (fullscreen_) {
      scroll_fullscreen(-3);
      render_fullscreen();
    }
  } else if (match("tui.altScreen.previousPrompt")) {
    jump_prompt(-1);
  } else if (match("tui.altScreen.nextPrompt")) {
    jump_prompt(1);
  } else if (match("app.model.cycleForward")) {
    cycle_model(1);
  } else if (match("app.model.cycleBackward")) {
    cycle_model(-1);
  } else {
    redraw = false;
  }

  if (redraw) {
    refresh_completion();
    draw_footer();
  }
}

void App::copy_last_message() {
  const std::string text = session::last_assistant_text(session_);
  if (text.empty()) {
    emit_line(paint("\u2717 没有可复制的 assistant 文本", c_error()));
    ensure_blank_line();
    draw_footer();
    return;
  }

  std::string error;
  if (copy_to_clipboard(text, error)) {
    emit_line(paint("\u2713 已复制 " + std::to_string(text.size()) + " 字符", c_success()));
  } else {
    // OSC 52 兜底；部分终端/tmux 需要显式开启。
    {
      std::lock_guard lock(io_);
      std::cout << "\x1b]52;c;" << base::base64_encode(text) << '\a' << std::flush;
    }
    emit_line(paint("\u00b7 剪贴板命令不可用，已尝试 OSC 52（" + error + "）", c_warning()));
  }
  ensure_blank_line();
  draw_footer();
}

void App::paste_clipboard() {
  std::string error;
  if (auto image = read_clipboard_image(error)) {
    if (!runtime_.model.image_input) {
      emit_line(paint("\u2717 当前模型不支持图片输入", c_error()));
    } else if (pending_images_.size() >= 8) {
      emit_line(paint("\u2717 一次最多附加 8 张图片", c_error()));
    } else if (image->bytes.size() > 8 * 1024 * 1024) {
      emit_line(paint("\u2717 剪贴板图片超过 8 MiB", c_error()));
    } else {
      pending_images_.push_back(
          agent::Json{{"type", "image"},
                      {"mimeType", image->mime},
                      {"data", base::base64_encode(image->bytes)},
                      {"bytes", image->bytes.size()}});
      emit_line(paint("\u2713 image attached from clipboard: " + image->mime + ", " +
                          std::to_string(image->bytes.size()) + " bytes",
                      c_success()));
    }
    ensure_blank_line();
    draw_footer();
    return;
  }

  if (auto text = read_clipboard_text(error)) {
    {
      std::lock_guard lock(io_);
      editor_.insert_paste(*text);
      refresh_completion();
    }
    if (running_ && steerable_.load(std::memory_order_relaxed)) {
      steering_active_.store(true, std::memory_order_relaxed);
    }
    draw_footer();
    return;
  }

  emit_line(paint("\u00b7 剪贴板不可用: " + error, c_dim()));
  ensure_blank_line();
  draw_footer();
}

bool App::handle_dropped_paths(std::string_view text) {
  std::vector<std::filesystem::path> paths;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t newline = text.find('\n', start);
    std::string line{text.substr(start, newline == std::string_view::npos
                                          ? std::string_view::npos
                                          : newline - start)};
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    line = trim_copy(line);
    if (!line.empty() && (line.front() == '"' || line.front() == '\'')) {
      const char quote = line.front();
      if (line.size() >= 2 && line.back() == quote) {
        line = line.substr(1, line.size() - 2);
      }
    }
    if (line.rfind("file://", 0) == 0) {
      line = line.substr(7);
    }
    if (!line.empty()) {
      std::filesystem::path path{line};
      if (path.is_relative()) {
        path = cwd_ / path;
      }
      std::error_code ec;
      if (!std::filesystem::is_regular_file(path, ec)) {
        return false;
      }
      if (!base::detect_image_mime(path)) {
        return false;
      }
      paths.push_back(std::move(path));
    }
    if (newline == std::string_view::npos) {
      break;
    }
    start = newline + 1;
  }
  if (paths.empty() || paths.size() > 8) {
    return false;
  }
  if (!runtime_.model.image_input) {
    emit_line(paint("\u2717 当前模型不支持图片输入", c_error()));
    ensure_blank_line();
    draw_footer();
    return true;
  }
  if (pending_images_.size() + paths.size() > 8) {
    emit_line(paint("\u2717 一次最多附加 8 张图片", c_error()));
    ensure_blank_line();
    draw_footer();
    return true;
  }
  for (const auto& path : paths) {
    std::string error;
    const auto image = base::read_image_file(path, error);
    if (!image) {
      emit_line(paint("\u2717 " + error, c_error()));
      ensure_blank_line();
      draw_footer();
      return true;
    }
    pending_images_.push_back(agent::Json{{"type", "image"},
                                          {"mimeType", image->mime},
                                          {"data", image->base64},
                                          {"bytes", image->bytes}});
    emit_line(paint("\u2713 image attached: " + path.filename().native() + ", " + image->mime +
                        ", " + std::to_string(image->bytes) + " bytes",
                    c_success()));
  }
  ensure_blank_line();
  draw_footer();
  return true;
}

void App::open_external_editor() {
  if (running_) {
    return;
  }
  enable_keyboard_protocol(false);
  if (fullscreen_) {
    std::lock_guard lock(io_);
    if (!transcript_.images().empty()) {
      std::cout << kitty_delete_all_sequence();
      for (auto& image : transcript_.images()) {
        image.transmitted = false;
      }
    }
    std::cout << "\x1b[?1000l\x1b[?1002l\x1b[?1006l\x1b[?2004l\x1b[?25h\x1b[?1049l" << std::flush;
  } else {
    std::lock_guard lock(io_);
    erase_footer_locked();
    if (!at_line_start_) {
      std::cout << '\n';
      at_line_start_ = true;
    }
    std::cout << "\x1b[?2004l\x1b[?25h" << std::flush;
  }
  terminal_.restore();

  std::string error;
  auto text = edit_externally(editor_.expanded_text(), error);

  std::string enable_error;
  if (!terminal_.enable(enable_error)) {
    std::fprintf(stderr, "pith: %s\n", enable_error.c_str());
    quit_ = true;
    return;
  }
  if (fullscreen_) {
    std::cout << "\x1b[?1049h\x1b[2J\x1b[H\x1b[?1000h\x1b[?1002h\x1b[?1006h\x1b[?2004h" << std::flush;
  } else {
    std::cout << "\x1b[?2004h" << std::flush;
  }
  enable_keyboard_protocol(true);

  if (!text) {
    emit_line(paint("\u2717 " + error, c_error()));
    ensure_blank_line();
  } else {
    editor_.set_text(*text, text->size());
  }
  refresh_completion();
  draw_footer();
}

void App::apply_tool_expansion(bool expanded) {
  std::size_t delta = 0;
  bool changed = false;
  for (auto& block : tool_blocks_) {
    if (!block.valid || block.line_count == 0) {
      continue;
    }
    const std::size_t start = block.start_line + delta;
    if (start > transcript_.lines().size()) {
      continue;
    }
    const std::size_t end = std::min(start + block.line_count, transcript_.lines().size());
    std::vector<std::string> replacement;
    if (expanded) {
      std::vector<std::string> raw;
      if (block.is_diff) {
        raw = format_diff_preview(block.text, 4000);
      } else {
        raw = format_indented_lines(block.text);
        if (raw.size() > 4000) {
          raw.resize(4000);
          raw.emplace_back(" \u2026");
        }
      }
      replacement.reserve(raw.size());
      for (const auto& line : raw) {
        if (block.is_diff) {
          const char* patch_color = line.starts_with("+")    ? c_success()
                                    : line.starts_with("-")  ? c_error()
                                    : line.starts_with("@@") ? c_accent()
                                                             : c_dim();
          replacement.push_back(paint(" " + line, patch_color));
        } else {
          replacement.push_back(paint(line, block.is_error ? c_error() : c_dim()));
        }
      }
    } else {
      replacement = block.collapsed_lines;
    }

    {
      std::lock_guard lock(io_);
      transcript_.lines().erase(transcript_.lines().begin() + static_cast<std::ptrdiff_t>(start),
                              transcript_.lines().begin() + static_cast<std::ptrdiff_t>(end));
      transcript_.lines().insert(transcript_.lines().begin() + static_cast<std::ptrdiff_t>(start),
                               replacement.begin(), replacement.end());
    }
    delta += replacement.size() - (end - start);
    block.start_line = start;
    block.line_count = replacement.size();
    block.expanded = expanded;
    changed = true;
  }

  if (!changed) {
    emit_line(paint("\u00b7 没有可展开的工具输出", c_dim()));
    ensure_blank_line();
    return;
  }
  tools_expanded_ = expanded;
  if (!tool_blocks_.empty() && tool_blocks_.back().text == last_tool_output_.text) {
    last_tool_output_ = tool_blocks_.back();
  }

  {
    std::lock_guard lock(io_);
    if (transcript_.lines().size() > kMaxTranscriptLines) {
      const std::size_t erased = transcript_.lines().size() - kMaxTranscriptLines;
      transcript_.lines().erase(transcript_.lines().begin(),
                              transcript_.lines().begin() + static_cast<std::ptrdiff_t>(erased));
      for (auto& block : tool_blocks_) {
        if (block.start_line >= erased) {
          block.start_line -= erased;
        } else {
          const std::size_t lost = erased - block.start_line;
          block.start_line = 0;
          block.line_count = block.line_count > lost ? block.line_count - lost : 0;
        }
      }
      adjust_prompt_lines(erased);
    }
  }
  render_fullscreen();
}

std::vector<std::string> App::tool_block_lines(std::size_t index, bool expanded) const {
  if (index >= tool_blocks_.size()) {
    return {};
  }
  const LastToolOutput& block = tool_blocks_[index];
  if (!expanded) {
    return block.collapsed_lines;
  }
  std::vector<std::string> raw;
  if (block.is_diff) {
    raw = format_diff_preview(block.text, 4000);
  } else {
    raw = format_indented_lines(block.text);
    if (raw.size() > 4000) {
      raw.resize(4000);
      raw.emplace_back(" \u2026");
    }
  }
  std::vector<std::string> replacement;
  replacement.reserve(raw.size());
  for (const auto& line : raw) {
    if (block.is_diff) {
      const char* patch_color = line.starts_with("+")    ? c_success()
                                : line.starts_with("-")  ? c_error()
                                : line.starts_with("@@") ? c_accent()
                                                         : c_dim();
      replacement.push_back(paint(" " + line, patch_color));
    } else {
      replacement.push_back(paint(line, block.is_error ? c_error() : c_dim()));
    }
  }
  return replacement;
}

bool App::toggle_tool_block_at(std::size_t line) {
  for (std::size_t index = 0; index < tool_blocks_.size(); ++index) {
    LastToolOutput& block = tool_blocks_[index];
    if (!block.valid || block.line_count == 0 || line < block.start_line ||
        line >= block.start_line + block.line_count) {
      continue;
    }
    const bool expanded = !block.expanded;
    std::vector<std::string> replacement = tool_block_lines(index, expanded);
    const std::size_t start = std::min(block.start_line, transcript_.lines().size());
    const std::size_t end = std::min(start + block.line_count, transcript_.lines().size());
    {
      std::lock_guard lock(io_);
      transcript_.lines().erase(transcript_.lines().begin() + static_cast<std::ptrdiff_t>(start),
                              transcript_.lines().begin() + static_cast<std::ptrdiff_t>(end));
      transcript_.lines().insert(transcript_.lines().begin() + static_cast<std::ptrdiff_t>(start),
                               replacement.begin(), replacement.end());
    }
    const auto delta = static_cast<long long>(replacement.size()) -
                       static_cast<long long>(end - start);
    block.start_line = start;
    block.line_count = replacement.size();
    block.expanded = expanded;

    const auto shift = [delta, end](std::size_t value) {
      if (delta >= 0) {
        return value + static_cast<std::size_t>(delta);
      }
      const std::size_t back = static_cast<std::size_t>(-delta);
      return value >= end + back ? value - back : end;
    };
    for (std::size_t i = index + 1; i < tool_blocks_.size(); ++i) {
      tool_blocks_[i].start_line = shift(tool_blocks_[i].start_line);
    }
    for (auto& prompt : transcript_.prompt_lines()) {
      if (prompt >= end) {
        prompt = shift(prompt);
      }
    }
    if (tool_stream_start_line_ >= end) {
      tool_stream_start_line_ = shift(tool_stream_start_line_);
    }

    if (transcript_.lines().size() > kMaxTranscriptLines) {
      const std::size_t erased = transcript_.lines().size() - kMaxTranscriptLines;
      std::lock_guard lock(io_);
      transcript_.lines().erase(transcript_.lines().begin(),
                              transcript_.lines().begin() + static_cast<std::ptrdiff_t>(erased));
      for (auto& other : tool_blocks_) {
        if (other.start_line >= erased) {
          other.start_line -= erased;
        } else {
          const std::size_t lost = erased - other.start_line;
          other.start_line = 0;
          other.line_count = other.line_count > lost ? other.line_count - lost : 0;
        }
      }
      adjust_prompt_lines(erased);
    }
    if (tool_blocks_.back().text == last_tool_output_.text) {
      last_tool_output_ = tool_blocks_.back();
    }
    render_fullscreen();
    return true;
  }
  return false;
}

void App::toggle_tool_output() {  if (!last_tool_output_.valid && tool_blocks_.empty()) {
    emit_line(paint("\u00b7 没有可展开的工具输出", c_dim()));
    ensure_blank_line();
    return;
  }

  const char* color = last_tool_output_.is_error ? c_error() : c_dim();
  if (!fullscreen_) {
    const bool expand = !tools_expanded_;
    tools_expanded_ = expand;
    last_tool_output_.expanded = expand;
    if (expand) {
      if (!last_tool_output_.valid) {
        emit_line(paint("\u00b7 没有可展开的工具输出；后续输出将保持展开", c_dim()));
        ensure_blank_line();
        return;
      }
      emit_line(paint("\u00b7\u00b7\u00b7 full output \u00b7\u00b7\u00b7", c_dim()));
      emit_indented(last_tool_output_.text, color);
      ensure_newline();
      ensure_blank_line();
      emit_line(paint("\u00b7 后续工具输出将展开；regular 历史无法回改", c_dim()));
    } else {
      emit_line(paint("\u00b7 后续工具输出已折叠；regular 历史无法回改", c_dim()));
    }
    ensure_blank_line();
    return;
  }

  if (!tool_blocks_.empty()) {
    apply_tool_expansion(!tools_expanded_);
    return;
  }

  std::vector<std::string> block;
  if (last_tool_output_.expanded) {
    block = last_tool_output_.collapsed_lines;
  } else {
    auto raw = format_indented_lines(last_tool_output_.text);
    if (raw.size() > 4000) {
      raw.resize(4000);
      raw.emplace_back(" \u2026");
    }
    block.reserve(raw.size());
    for (const auto& line : raw) {
      block.push_back(paint(line, color));
    }
  }

  {
    std::lock_guard lock(io_);
    std::size_t start = std::min(last_tool_output_.start_line, transcript_.lines().size());
    const std::size_t end =
        std::min(start + last_tool_output_.line_count, transcript_.lines().size());
    transcript_.lines().erase(transcript_.lines().begin() + static_cast<std::ptrdiff_t>(start),
                            transcript_.lines().begin() + static_cast<std::ptrdiff_t>(end));
    transcript_.lines().insert(transcript_.lines().begin() + static_cast<std::ptrdiff_t>(start),
                             block.begin(), block.end());
    std::size_t erased = 0;
    if (transcript_.lines().size() > kMaxTranscriptLines) {
      erased = transcript_.lines().size() - kMaxTranscriptLines;
      transcript_.lines().erase(transcript_.lines().begin(),
                              transcript_.lines().begin() + static_cast<std::ptrdiff_t>(erased));
    }
    last_tool_output_.start_line = start > erased ? start - erased : 0;
    last_tool_output_.line_count = block.size();
    last_tool_output_.expanded = !last_tool_output_.expanded;
  }
  render_fullscreen();
}

std::string App::selected_text() const {
  if (!selection_.active) {
    return {};
  }
  std::size_t start_line = selection_.start_line;
  std::size_t start_col = selection_.start_col;
  std::size_t end_line = selection_.end_line;
  std::size_t end_col = selection_.end_col;
  if (start_line > end_line || (start_line == end_line && start_col > end_col)) {
    std::swap(start_line, end_line);
    std::swap(start_col, end_col);
  }
  std::string out;
  for (std::size_t line = start_line; line <= end_line; ++line) {
    if (line >= transcript_.lines().size()) {
      break;
    }
    const std::string plain = strip_ansi(transcript_.lines()[line]);
    const std::size_t begin = line == start_line ? start_col : 0;
    const std::size_t end = line == end_line ? end_col + 1 : plain.size() * 2;
    if (!out.empty()) {
      out.push_back('\n');
    }
    out += slice_columns(plain, begin, end);
  }
  return out;
}

void App::copy_selection() {
  const std::string text = selected_text();
  selection_ = Selection{};
  if (text.empty()) {
    render_fullscreen();
    return;
  }
  std::string error;
  if (copy_to_clipboard(text, error)) {
    emit_line(paint("\u2713 已复制 " + std::to_string(text.size()) + " 字符", c_success()));
  } else {
    {
      std::lock_guard lock(io_);
      std::cout << "\x1b]52;c;" << base::base64_encode(text) << '\a' << std::flush;
    }
    emit_line(paint("\u00b7 剪贴板命令不可用，已尝试 OSC 52（" + error + "）", c_warning()));
  }
  ensure_blank_line();
  render_fullscreen();
}

void App::handle_mouse(const MouseEvent& event) {
  if (!fullscreen_) {
    return;
  }
  // 去掉 shift/meta/ctrl 修饰位。
  const int button = event.button & ~(4 | 8 | 16);

  if (button == 64 || button == 65) {
    // 64 = 滚轮上，65 = 滚轮下。
    const bool wheel_up = button == 64;
    const bool picker_open = !completion_.items.empty() || model_picker_.active ||
                             session_picker_.active || tree_picker_.active;
    if (!picker_open) {
      // 内容区：滚轮上查看更早内容（增大 offset）。
      scroll_fullscreen(wheel_up ? 3 : -3);
      render_fullscreen();
      return;
    }
    const int delta = wheel_up ? -1 : 1;
    if (tree_picker_.active) {
      move_tree_picker(delta);
    } else if (session_picker_.active) {
      move_session_picker(delta);
    } else if (model_picker_.active) {
      move_model_picker(delta);
    } else {
      move_completion(delta);
    }
    draw_footer();
    return;
  }

  if (button != 0) {
    if (button == 32 && selection_.dragging) {
      if (event.y > 0 && static_cast<std::size_t>(event.y) < footer_top_row_) {
        const std::size_t line = transcript_.viewport_start() + static_cast<std::size_t>(event.y) - 1;
        selection_.end_line = std::min(line, transcript_.lines().size());
        selection_.end_col = event.x > 0 ? static_cast<std::size_t>(event.x - 1) : 0;
        render_fullscreen();
      }
    }
    return;
  }

  const bool in_content =
      event.y > 0 && static_cast<std::size_t>(event.y) < footer_top_row_;
  const std::size_t content_line =
      in_content ? transcript_.viewport_start() + static_cast<std::size_t>(event.y) - 1 : 0;
  const std::size_t content_col = event.x > 0 ? static_cast<std::size_t>(event.x - 1) : 0;

  FooterHit hit;
  const auto row = static_cast<long long>(event.y) - static_cast<long long>(footer_top_row_);
  if (row >= 0 && static_cast<std::size_t>(row) < footer_hits_.size()) {
    hit = footer_hits_[static_cast<std::size_t>(row)];
  }

  if (event.pressed) {
    if (in_content) {
      selection_ = Selection{};
      selection_.active = true;
      selection_.dragging = true;
      selection_.start_line = std::min(content_line, transcript_.lines().size());
      selection_.start_col = content_col;
      selection_.end_line = selection_.start_line;
      selection_.end_col = selection_.start_col;
      mouse_pressed_ = FooterHit{};
      return;
    }
    mouse_pressed_ = hit;
    if (hit.kind == FooterHit::Kind::None) {
      return;
    }
    switch (hit.kind) {
    case FooterHit::Kind::Completion:
      if (hit.index < completion_.items.size()) {
        completion_.selected = hit.index;
      }
      break;
    case FooterHit::Kind::Model:
      if (hit.index < model_picker_.items.size()) {
        model_picker_.selected = hit.index;
      }
      break;
    case FooterHit::Kind::Session:
      if (hit.index < session_picker_.items.size()) {
        session_picker_.selected = hit.index;
      }
      break;
    case FooterHit::Kind::Tree:
      if (hit.index < tree_picker_.items.size()) {
        tree_picker_.selected = hit.index;
      }
      break;
    case FooterHit::Kind::None:
      break;
    }
    draw_footer();
    return;
  }

  // 释放：内容区拖选结束后复制；未移动则按点击处理。
  if (selection_.dragging) {
    const bool moved = selection_.start_line != selection_.end_line ||
                       selection_.start_col != selection_.end_col;
    const std::size_t line = selection_.start_line;
    selection_.dragging = false;
    if (moved) {
      copy_selection();
      return;
    }
    selection_.active = false;
    if (!toggle_tool_block_at(line) && transcript_.scroll_offset() > 0) {
      transcript_.scroll_offset() = 0;
      render_fullscreen();
    }
    return;
  }

  // 释放：与按下时同一目标才激活，避免拖动误触。
  const FooterHit pressed = mouse_pressed_;
  mouse_pressed_ = FooterHit{};
  if (hit.kind == FooterHit::Kind::None || hit.kind != pressed.kind || hit.index != pressed.index) {
    return;
  }

  switch (hit.kind) {
  case FooterHit::Kind::Completion:
    if (hit.index < completion_.items.size()) {
      completion_.selected = hit.index;
      apply_selected_completion();
      refresh_completion();
    }
    break;
  case FooterHit::Kind::Model:
    if (hit.index < model_picker_.items.size()) {
      model_picker_.selected = hit.index;
      apply_model_picker();
    }
    break;
  case FooterHit::Kind::Session:
    if (hit.index < session_picker_.items.size()) {
      session_picker_.selected = hit.index;
      apply_session_picker();
    }
    break;
  case FooterHit::Kind::Tree:
    if (hit.index < tree_picker_.items.size()) {
      tree_picker_.selected = hit.index;
      apply_tree_picker(false);
    }
    break;
  case FooterHit::Kind::None:
    break;
  }
  draw_footer();
}

void App::handle_trust_key(const Key& key) {
  const bool yes = key.kind == Key::Kind::Char && (key.text == "y" || key.text == "Y");
  const bool no = (key.kind == Key::Kind::Char && (key.text == "n" || key.text == "N")) ||
                  key.kind == Key::Kind::Escape;
  if (!yes && !no) {
    return;
  }
  const auto saved = context::save_project_trust(runtime_.agent_dir, cwd_, yes);
  if (!saved) {
    emit_line(paint("\u2717 " + saved.error().message, c_error()));
  } else if (yes) {
    emit_line(paint("\u2713 已信任项目资源；重启后加载 skills/prompts/AGENTS.md", c_success()));
  } else {
    emit_line(paint("\u00b7 已拒绝项目资源；后续不再询问", c_dim()));
  }
  trust_prompt_active_ = false;
  draw_footer();
}

void App::handle_key(const Key& key) {
  if (trust_prompt_active_) {
    handle_trust_key(key);
    return;
  }
  if (!keybindings_.matches("app.interrupt", key)) {
    last_escape_valid_ = false;
  }
  if (!keybindings_.matches("app.clear", key)) {
    last_ctrl_c_valid_ = false;
  }
  if (key.kind == Key::Kind::Mouse) {
    handle_mouse(key.mouse);
    return;
  }
  if (selection_.active && key.kind == Key::Kind::Escape) {
    selection_ = Selection{};
    render_fullscreen();
    return;
  }
  if (search_.active) {
    handle_search_key(key);
    return;
  }
  if (permission_pending_.load(std::memory_order_relaxed)) {
    handle_permission_key(key);
    return;
  }
  if (running_) {
    const bool cancel_completion =
        !completion_.items.empty() && keybindings_.matches("tui.select.cancel", key);
    if (!cancel_completion && keybindings_.matches("app.interrupt", key)) {
      // pi 语义：Esc 中止，并把尚未消费的队列恢复到编辑器。
      restore_queue_to_editor();
      loop_.abort();
      shell_abort_.store(true, std::memory_order_relaxed);
      notify_abort();
      return;
    }
    if (!cancel_completion && keybindings_.matches("app.clear", key)) {
      // Ctrl+C 清空输入（双击退出），不再中止任务；中止用 Esc。
      handle_ctrl_c();
      return;
    }
    if (steerable_.load(std::memory_order_relaxed)) {
      handle_steering_key(key);
    }
    return;
  }
  handle_idle_key(key);
}

void App::open_search(std::string initial) {
  if (!fullscreen_) {
    emit_line(
        paint("transcript 搜索仅支持 fullscreen 模式（regular 请用终端回滚搜索）", c_warning()));
    ensure_blank_line();
    draw_footer();
    return;
  }
  completion_ = CompletionState{};
  model_picker_.active = false;
  session_picker_.active = false;
  tree_picker_.active = false;
  search_.active = true;
  search_.query = std::move(initial);
  search_.selected = 0;
  update_search();
  jump_to_search();
  render_fullscreen();
}

void App::close_search() {
  search_ = SearchState{};
  render_fullscreen();
}

void App::update_search() {
  search_.matches = search_transcript(transcript_.lines(), search_.query);
  if (search_.matches.empty()) {
    search_.selected = 0;
  } else if (search_.selected >= search_.matches.size()) {
    search_.selected = search_.matches.size() - 1;
  }
}

void App::jump_to_search() {
  if (search_.matches.empty()) {
    transcript_.scroll_offset() = 0;
    return;
  }
  const std::size_t line = search_.matches[search_.selected].line;
  const std::size_t height = terminal_height();
  // footer 行数：两条分隔线 + 查询行 + 最多 6 条结果 + cwd + status。
  const std::size_t footer_height = 4 + std::min<std::size_t>(search_.matches.size(), 6) + 1;
  const std::size_t viewport = height > footer_height ? height - footer_height : 1;
  const std::size_t total = transcript_.lines().size();
  const std::size_t max_start = total > viewport ? total - viewport : 0;
  std::size_t start = line > viewport / 2 ? line - viewport / 2 : 0;
  start = std::min(start, max_start);
  transcript_.scroll_offset() = max_start > start ? max_start - start : 0;
}

void App::move_search(int delta) {
  if (search_.matches.empty()) {
    return;
  }
  const auto size = static_cast<long long>(search_.matches.size());
  auto index = static_cast<long long>(search_.selected) + delta;
  index %= size;
  if (index < 0) {
    index += size;
  }
  search_.selected = static_cast<std::size_t>(index);
  jump_to_search();
  render_fullscreen();
}

void App::handle_search_key(const Key& key) {
  if (key.kind == Key::Kind::Char) {
    search_.query += key.text;
    search_.selected = 0;
    update_search();
    jump_to_search();
    render_fullscreen();
    return;
  }
  if (key.kind == Key::Kind::Backspace) {
    if (!search_.query.empty()) {
      const std::size_t previous = pi::utf8::prev_codepoint(search_.query, search_.query.size());
      search_.query.erase(previous);
      search_.selected = 0;
      update_search();
      jump_to_search();
      render_fullscreen();
    }
    return;
  }
  if (key.kind == Key::Kind::CtrlU) {
    search_.query.clear();
    search_.selected = 0;
    update_search();
    jump_to_search();
    render_fullscreen();
    return;
  }
  if (key.kind == Key::Kind::Down || key.kind == Key::Kind::Tab) {
    move_search(1);
    return;
  }
  if (key.kind == Key::Kind::Up) {
    move_search(-1);
    return;
  }
  if (key.kind == Key::Kind::Enter || key.kind == Key::Kind::CtrlN) {
    move_search(1);
    return;
  }
  if (key.kind == Key::Kind::Escape || key.kind == Key::Kind::CtrlC) {
    close_search();
  }
}

bool App::confirm_tool_call(const std::string& tool, const provider::Json& args,
                            const std::string& reason, const std::atomic_bool* abort) {
  {
    std::lock_guard lock(permission_mutex_);
    permission_answer_ = false;
  }
  {
    std::lock_guard lock(io_);
    permission_tool_ = tool;
    permission_reason_ = reason;
    permission_args_ = args;
  }
  permission_pending_.store(true, std::memory_order_relaxed);
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();

  std::unique_lock wait_lock(permission_mutex_);
  while (!permission_answer_) {
    if (abort != nullptr && abort->load(std::memory_order_relaxed)) {
      break;
    }
    permission_cv_.wait_for(wait_lock, std::chrono::milliseconds(50));
  }
  const bool allowed = permission_answer_;
  permission_answer_ = false;
  wait_lock.unlock();

  permission_pending_.store(false, std::memory_order_relaxed);
  {
    std::lock_guard lock(io_);
    permission_tool_.clear();
    permission_reason_.clear();
    permission_args_ = provider::Json::object();
  }
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();
  return allowed && (abort == nullptr || !abort->load(std::memory_order_relaxed));
}

void App::handle_permission_key(const Key& key) {
  bool allow = false;
  bool decided = false;
  if (key.kind == Key::Kind::Char && (key.text == "y" || key.text == "Y")) {
    allow = true;
    decided = true;
  } else if ((key.kind == Key::Kind::Char && (key.text == "n" || key.text == "N")) ||
             key.kind == Key::Kind::Escape) {
    decided = true;
  } else if (key.kind == Key::Kind::CtrlC) {
    loop_.abort();
    decided = true;
  }
  if (!decided) {
    return;
  }

  permission_pending_.store(false, std::memory_order_relaxed);
  {
    std::lock_guard lock(permission_mutex_);
    permission_answer_ = allow;
  }
  permission_cv_.notify_all();
  {
    std::lock_guard lock(io_);
    permission_tool_.clear();
    permission_reason_.clear();
    permission_args_ = provider::Json::object();
  }
  prompt_dirty_.store(true, std::memory_order_relaxed);
  draw_footer();
}

void App::handle_steering_key(const Key& key) {
  using Kind = Key::Kind;
  const auto match = [this, &key](std::string_view action) {
    return keybindings_.matches(action, key);
  };

  // completion_ 与 editor_ 会被 fullscreen 的 worker 读取，统一在 io_ 下修改。
  const auto edit = [this](void (LineEditor::*operation)()) {
    {
      std::lock_guard lock(io_);
      (editor_.*operation)();
      refresh_completion();
    }
    steering_active_.store(true, std::memory_order_relaxed);
    draw_footer();
  };
  const auto redraw = [this] {
    steering_active_.store(true, std::memory_order_relaxed);
    draw_footer();
  };

  if (key.kind == Kind::Paste) {
    if (handle_dropped_paths(key.text)) {
      return;
    }
    {
      std::lock_guard lock(io_);
      editor_.insert_paste(key.text);
      refresh_completion();
    }
    redraw();
    return;
  }

  if (key.kind == Kind::Char &&
      (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
    {
      std::lock_guard lock(io_);
      editor_.insert(key.text);
      refresh_completion();
    }
    redraw();
    return;
  }

  if (!completion_.items.empty()) {
    if (match("tui.select.up")) {
      {
        std::lock_guard lock(io_);
        move_completion(-1);
      }
      redraw();
      return;
    }
    if (match("tui.select.down")) {
      {
        std::lock_guard lock(io_);
        move_completion(1);
      }
      redraw();
      return;
    }
    if (match("tui.input.tab") || match("tui.select.confirm")) {
      {
        std::lock_guard lock(io_);
        apply_selected_completion();
        refresh_completion();
      }
      redraw();
      return;
    }
    if (match("tui.select.cancel")) {
      {
        std::lock_guard lock(io_);
        completion_ = CompletionState{};
      }
      redraw();
      return;
    }
  }

  if (match("tui.input.newLine")) {
    {
      std::lock_guard lock(io_);
      editor_.insert("\n");
      refresh_completion();
    }
    redraw();
    return;
  }

  if (match("app.message.followUp")) {
    submit_follow_up();
    return;
  }

  if (match("app.clipboard.pasteImage")) {
    paste_clipboard();
    return;
  }

  if (match("app.message.dequeue")) {
    dequeue_queued();
    return;
  }

  if (match("tui.input.submit")) {
    submit_steering();
    return;
  }

  if (match("tui.editor.deleteCharBackward")) {
    edit(&LineEditor::backspace);
  } else if (match("tui.editor.deleteCharForward")) {
    edit(&LineEditor::delete_forward);
  } else if (match("tui.editor.cursorLeft")) {
    edit(&LineEditor::move_left);
  } else if (match("tui.editor.cursorRight")) {
    edit(&LineEditor::move_right);
  } else if (match("tui.editor.cursorWordLeft")) {
    edit(&LineEditor::move_word_left);
  } else if (match("tui.editor.cursorWordRight")) {
    edit(&LineEditor::move_word_right);
  } else if (match("tui.editor.cursorLineStart")) {
    edit(&LineEditor::move_home);
  } else if (match("tui.editor.cursorLineEnd")) {
    edit(&LineEditor::move_end);
  } else if (match("tui.editor.deleteWordBackward")) {
    edit(&LineEditor::delete_word_backward);
  } else if (match("tui.editor.deleteWordForward")) {
    edit(&LineEditor::delete_word_forward);
  } else if (match("tui.editor.deleteToLineStart")) {
    edit(&LineEditor::delete_to_start);
  } else if (match("tui.editor.deleteToLineEnd")) {
    edit(&LineEditor::delete_to_end);
  } else if (match("tui.editor.undo")) {
    {
      std::lock_guard lock(io_);
      editor_.undo();
      refresh_completion();
    }
    redraw();
  } else if (match("tui.editor.yank")) {
    edit(&LineEditor::yank);
  } else if (match("tui.editor.yankPop")) {
    edit(&LineEditor::yank_pop);
  } else if (match("tui.editor.historyPrevious") || match("tui.editor.cursorUp")) {
    {
      std::lock_guard lock(io_);
      if (!editor_.move_up()) {
        editor_.history_prev();
      }
    }
    redraw();
  } else if (match("tui.editor.historyNext") || match("tui.editor.cursorDown")) {
    {
      std::lock_guard lock(io_);
      if (!editor_.move_down()) {
        editor_.history_next();
      }
    }
    redraw();
  } else if (match("tui.editor.pageUp")) {
    if (fullscreen_) {
      scroll_fullscreen(static_cast<int>(std::max<std::size_t>(1, terminal_height())));
      render_fullscreen();
    }
  } else if (match("tui.editor.pageDown")) {
    if (fullscreen_) {
      scroll_fullscreen(-static_cast<int>(std::max<std::size_t>(1, terminal_height())));
      render_fullscreen();
    }
  } else if (match("tui.altScreen.top")) {
    if (fullscreen_) {
      transcript_.scroll_offset() = transcript_.lines().size();
      render_fullscreen();
    }
  } else if (match("tui.altScreen.bottom")) {
    if (fullscreen_) {
      transcript_.scroll_offset() = 0;
      render_fullscreen();
    }
  } else if (match("tui.altScreen.lineUp")) {
    if (fullscreen_) {
      scroll_fullscreen(3);
      render_fullscreen();
    }
  } else if (match("tui.altScreen.lineDown")) {
    if (fullscreen_) {
      scroll_fullscreen(-3);
      render_fullscreen();
    }
  } else if (match("tui.altScreen.previousPrompt")) {
    jump_prompt(-1);
  } else if (match("tui.altScreen.nextPrompt")) {
    jump_prompt(1);
  } else if (match("app.thinking.cycle")) {
    cycle_thinking(1);
    redraw();
  } else if (match("app.thinking.toggle")) {
    toggle_thinking();
  }
}

void App::submit_steering() {
  std::string text;
  {
    // fullscreen 下 worker 的 render_fullscreen 会读取 editor_。
    std::lock_guard lock(io_);
    if (editor_.empty()) {
      return;
    }
    text = editor_.take();
  }
  const std::string trimmed = trim_copy(text);
  if (trimmed.empty()) {
    draw_footer();
    return;
  }

  std::string payload = text;
  std::string expand_error;
  if (auto expanded = context::expand_input(trimmed, resources_, &expand_error)) {
    payload = std::move(*expanded);
  } else if (!expand_error.empty()) {
    emit_line(paint("\u2717 " + expand_error, c_error()));
    {
      std::lock_guard lock(io_);
      editor_.set_text(text, text.size());
    }
    draw_footer();
    return;
  }
  loop_.steer(std::move(payload));
  emit_line(paint(" \u21b3 queued: " +
                      clip(one_line(trimmed), usable_width() > 16 ? usable_width() - 12 : 4),
                  c_dim()));
  steering_active_.store(true, std::memory_order_relaxed);
  draw_footer();
}


} // namespace pi::tui
