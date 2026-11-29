#include "frontend/tui/app.hpp"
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

  if (pickers_.login.active) {
    if (pickers_.login.entering_key) {
      if (match("tui.select.confirm")) {
        save_login_key();
      } else if (match("tui.select.cancel")) {
        pickers_.login.entering_key = false;
        pickers_.login.key.clear();
        draw_footer();
      } else if (key.kind == Kind::Char &&
                 (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
        pickers_.login.key += key.text;
        draw_footer();
      } else if (key.kind == Kind::Backspace) {
        if (!pickers_.login.key.empty()) {
          const std::size_t prev =
              pi::utf8::prev_codepoint(pickers_.login.key, pickers_.login.key.size());
          pickers_.login.key.erase(prev);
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
      pickers_.login.active = false;
      draw_footer();
    }
    return;
  }

  if (pickers_.scoped_models.active) {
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
      for (auto& item : pickers_.scoped_models.items) {
        item.enabled = true;
      }
      draw_footer();
    } else if (id == "ctrl+x") {
      for (auto& item : pickers_.scoped_models.items) {
        item.enabled = false;
      }
      draw_footer();
    } else if (id == "ctrl+s") {
      save_scoped_models();
    } else if (match("tui.select.cancel")) {
      pickers_.scoped_models.active = false;
      draw_footer();
    }
    return;
  }

  if (pickers_.settings.active) {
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
      pickers_.settings.active = false;
      draw_footer();
    }
    return;
  }

  if (pickers_.tree.active) {
    const std::string key_id = Keybindings::key_id(key);
    if (pickers_.tree.labeling) {
      if (match("tui.select.confirm")) {
        commit_tree_label();
      } else if (match("tui.select.cancel")) {
        pickers_.tree.labeling = false;
        pickers_.tree.label_buffer.clear();
        pickers_.tree.label_target.clear();
        draw_footer();
      } else if (key.kind == Kind::Char &&
                 (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
        pickers_.tree.label_buffer += key.text;
        draw_footer();
      } else if (key.kind == Kind::Backspace) {
        if (!pickers_.tree.label_buffer.empty()) {
          const std::size_t prev = pi::utf8::prev_codepoint(
              pickers_.tree.label_buffer, pickers_.tree.label_buffer.size());
          pickers_.tree.label_buffer.erase(prev);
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
      pickers_.tree.active = false;
      draw_footer();
    } else if (key_id == "ctrl+left") {
      if (pickers_.tree.selected < pickers_.tree.items.size()) {
        const std::string id = pickers_.tree.items[pickers_.tree.selected].id;
        for (const auto& item : pickers_.tree.all_items) {
          if (item.id == id && item.has_children) {
            pickers_.tree.collapsed.insert(id);
            rebuild_tree_visible();
            break;
          }
        }
      }
      draw_footer();
    } else if (key_id == "ctrl+right") {
      if (pickers_.tree.selected < pickers_.tree.items.size()) {
        pickers_.tree.collapsed.erase(pickers_.tree.items[pickers_.tree.selected].id);
        rebuild_tree_visible();
      }
      draw_footer();
    } else if (key_id == "ctrl+d" || key_id == "ctrl+a" || key_id == "ctrl+t" ||
               key_id == "ctrl+u" || key_id == "ctrl+l") {
      if (key_id == "ctrl+t") {
        pickers_.tree.filter = TreePicker::Filter::NoTools;
      } else if (key_id == "ctrl+u") {
        pickers_.tree.filter = TreePicker::Filter::UserOnly;
      } else if (key_id == "ctrl+l") {
        pickers_.tree.filter = TreePicker::Filter::LabeledOnly;
      } else {
        pickers_.tree.filter = TreePicker::Filter::All;
      }
      update_tree_filter();
      draw_footer();
    } else if (key_id == "alt+t") {
      pickers_.tree.show_label_time = !pickers_.tree.show_label_time;
      draw_footer();
    } else if (key_id == "shift+l" || key_id == "alt+l") {
      if (pickers_.tree.selected < pickers_.tree.items.size()) {
        const std::string id = pickers_.tree.items[pickers_.tree.selected].id;
        pickers_.tree.label_target = id;
        const auto found = pickers_.tree.labels.find(id);
        pickers_.tree.label_buffer =
            found == pickers_.tree.labels.end() ? std::string{} : found->second;
        pickers_.tree.labeling = true;
      }
      draw_footer();
    } else if (key.kind == Kind::Char &&
               (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
      pickers_.tree.query += key.text;
      update_tree_filter();
      draw_footer();
    } else if (key.kind == Kind::Backspace) {
      if (!pickers_.tree.query.empty()) {
        const std::size_t prev =
            pi::utf8::prev_codepoint(pickers_.tree.query, pickers_.tree.query.size());
        pickers_.tree.query.erase(prev);
        update_tree_filter();
      }
      draw_footer();
    }
    return;
  }

  if (pickers_.session.active) {
    const std::string key_id = Keybindings::key_id(key);
    if (pickers_.session.renaming) {
      if (match("tui.select.confirm")) {
        commit_session_rename();
      } else if (match("tui.select.cancel")) {
        pickers_.session.renaming = false;
        pickers_.session.rename_buffer.clear();
        draw_footer();
      } else if (key.kind == Kind::Char &&
                 (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
        pickers_.session.rename_buffer += key.text;
        draw_footer();
      } else if (key.kind == Kind::Backspace) {
        if (!pickers_.session.rename_buffer.empty()) {
          const std::size_t prev = pi::utf8::prev_codepoint(
              pickers_.session.rename_buffer, pickers_.session.rename_buffer.size());
          pickers_.session.rename_buffer.erase(prev);
        }
        draw_footer();
      }
      return;
    }

    if (key_id != "ctrl+d") {
      pickers_.session.pending_delete.clear();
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
      pickers_.session.active = false;
      draw_footer();
    } else if (key_id == "ctrl+r") {
      if (!pickers_.session.items.empty()) {
        pickers_.session.renaming = true;
        pickers_.session.rename_buffer =
            pickers_.session.items[pickers_.session.selected].name;
      }
      draw_footer();
    } else if (key_id == "ctrl+d") {
      delete_selected_session();
    } else if (key_id == "ctrl+s") {
      pickers_.session.sort_by_name = !pickers_.session.sort_by_name;
      update_session_filter();
      draw_footer();
    } else if (key_id == "ctrl+p") {
      pickers_.session.show_path = !pickers_.session.show_path;
      draw_footer();
    } else if (key.kind == Kind::Char &&
               (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
      pickers_.session.query += key.text;
      update_session_filter();
      draw_footer();
    } else if (key.kind == Kind::Backspace) {
      if (!pickers_.session.query.empty()) {
        const std::size_t prev =
            pi::utf8::prev_codepoint(pickers_.session.query, pickers_.session.query.size());
        pickers_.session.query.erase(prev);
        update_session_filter();
      }
      draw_footer();
    }
    return;
  }

  if (pickers_.model.active) {
    if (match("tui.select.up")) {
      move_model_picker(-1);
      draw_footer();
    } else if (match("tui.select.down")) {
      move_model_picker(1);
      draw_footer();
    } else if (match("tui.select.confirm")) {
      apply_model_picker();
    } else if (match("tui.select.cancel")) {
      pickers_.model.active = false;
      draw_footer();
    } else if (key.kind == Kind::Char &&
               (key.modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
      pickers_.model.query += key.text;
      update_model_filter();
      draw_footer();
    } else if (key.kind == Kind::Backspace || match("tui.editor.deleteCharBackward")) {
      if (!pickers_.model.query.empty()) {
        const std::size_t prev =
            pi::utf8::prev_codepoint(pickers_.model.query, pickers_.model.query.size());
        pickers_.model.query.erase(prev);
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

  if (!pickers_.completion.items.empty()) {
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
      pickers_.completion = CompletionState{};
      draw_footer();
      return;
    }
    if (match("tui.select.confirm")) {
      const CompletionItem item = pickers_.completion.items[pickers_.completion.selected];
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

  // 插件快捷键：按 manifest 声明的 key 触发对应 /command。
  if (runtime_.plugins) {
    for (const auto& command : runtime_.plugins->commands()) {
      if (!keybindings_.matches("plugin." + command.name, key)) {
        continue;
      }
      const std::string line = "/" + command.name;
      {
        std::lock_guard lock(io_);
        editor_.set_text(line, line.size());
      }
      submit();
      return;
    }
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
    pickers_.completion = CompletionState{};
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
      {
        std::lock_guard lock(io_);
        transcript_.scroll_offset() = transcript_.lines().size();
      }
      render_fullscreen();
    }
  } else if (match("tui.altScreen.bottom")) {
    if (fullscreen_) {
      {
        std::lock_guard lock(io_);
        transcript_.scroll_offset() = 0;
      }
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
  if (plugin_ui_.active) {
    handle_plugin_ui_key(key);
    return;
  }
  if (permission_pending_.load(std::memory_order_relaxed)) {
    handle_permission_key(key);
    return;
  }
  if (running_) {
    const bool cancel_completion =
        !pickers_.completion.items.empty() && keybindings_.matches("tui.select.cancel", key);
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

void App::handle_steering_key(const Key& key) {
  using Kind = Key::Kind;
  const auto match = [this, &key](std::string_view action) {
    return keybindings_.matches(action, key);
  };

  // pickers_.completion 与 editor_ 会被 fullscreen 的 worker 读取，统一在 io_ 下修改。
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

  if (!pickers_.completion.items.empty()) {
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
        pickers_.completion = CompletionState{};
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
      {
        std::lock_guard lock(io_);
        transcript_.scroll_offset() = transcript_.lines().size();
      }
      render_fullscreen();
    }
  } else if (match("tui.altScreen.bottom")) {
    if (fullscreen_) {
      {
        std::lock_guard lock(io_);
        transcript_.scroll_offset() = 0;
      }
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
  auto expanded = context::expand_input(trimmed, resources_);
  if (!expanded) {
    emit_line(paint("\u2717 " + expanded.error().message, c_error()));
    {
      std::lock_guard lock(io_);
      editor_.set_text(text, text.size());
    }
    draw_footer();
    return;
  }
  if (*expanded) {
    payload = std::move(**expanded);
  }
  loop_.steer(std::move(payload));
  emit_line(paint(" \u21b3 queued: " +
                      clip(one_line(trimmed), usable_width() > 16 ? usable_width() - 12 : 4),
                  c_dim()));
  steering_active_.store(true, std::memory_order_relaxed);
  draw_footer();
}


} // namespace pi::tui
