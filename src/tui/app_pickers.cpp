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

void App::refresh_completion() {
  const std::string& text = editor_.text();
  const std::size_t cursor = editor_.cursor();
  std::size_t start = cursor;
  while (start > 0 && text[start - 1] != ' ' && text[start - 1] != '\t' &&
         text[start - 1] != '\n') {
    --start;
  }
  if (start < text.size() && text[start] == '@' && !file_index_ready_) {
    file_index_ = build_file_index(cwd_);
    file_index_ready_ = true;
  }
  auto state = detect_completion(text, cursor, resources_, file_index_);
  if (!state) {
    pickers_.completion = CompletionState{};
    return;
  }
  pickers_.completion = std::move(*state);
}

void App::move_completion(int delta) { move_selection(pickers_.completion.selected, pickers_.completion.items.size(), delta); }

bool App::apply_selected_completion() {
  if (pickers_.completion.items.empty()) {
    return false;
  }
  pickers_.completion.selected = std::min(pickers_.completion.selected, pickers_.completion.items.size() - 1);
  const CompletionItem item = pickers_.completion.items[pickers_.completion.selected];
  std::size_t new_cursor = editor_.cursor();
  const std::string current = editor_.text();
  std::string updated = apply_completion(current, editor_.cursor(), pickers_.completion, item, new_cursor);
  editor_.set_text(std::move(updated), new_cursor);
  refresh_completion();
  return true;
}

void App::open_model_picker() {
  pickers_.completion = CompletionState{};
  pickers_.model.query.clear();
  pickers_.model.all_items = runtime_.registry.search("");
  pickers_.model.items = pickers_.model.all_items;
  pickers_.model.selected = 0;
  for (std::size_t i = 0; i < pickers_.model.items.size(); ++i) {
    const auto* item = pickers_.model.items[i];
    if (item->provider == runtime_.model.provider && item->id == runtime_.model.id) {
      pickers_.model.selected = i;
      break;
    }
  }
  pickers_.model.active = !pickers_.model.items.empty();
}

void App::update_model_filter() {
  if (pickers_.model.query.empty()) {
    pickers_.model.items = pickers_.model.all_items;
  } else {
    pickers_.model.items = runtime_.registry.search(pickers_.model.query);
  }
  pickers_.model.selected = 0;
  pickers_.model.active = !pickers_.model.all_items.empty();
}

void App::move_model_picker(int delta) { move_selection(pickers_.model.selected, pickers_.model.items.size(), delta); }

void App::apply_model_picker() {
  if (!pickers_.model.active || pickers_.model.items.empty()) {
    return;
  }
  const provider::ModelInfo* item = pickers_.model.items[pickers_.model.selected];
  const std::string pattern = item->provider + "/" + item->id;
  pickers_.model.active = false;
  auto switched = runtime_.switch_model(pattern, "", loop_.options());
  if (switched) {
    loop_.cancel_cache_warming();
    model_ = switched->id;
    emit_line(paint("\u2713 model \u2192 " + switched->provider + "/" + switched->id,
                    c_success()));
  } else {
    emit_line(paint("\u2717 " + switched.error().message, c_error()));
  }
  ensure_blank_line();
  draw_footer();
}

void App::cycle_model(int delta) {
  const auto& cycle = runtime_.model_cycle;
  if (cycle.empty()) {
    return;
  }
  long long index = -1;
  for (std::size_t i = 0; i < cycle.size(); ++i) {
    if (cycle[i]->provider == runtime_.model.provider && cycle[i]->id == runtime_.model.id) {
      index = static_cast<long long>(i);
      break;
    }
  }
  const auto size = static_cast<long long>(cycle.size());
  if (index < 0) {
    index = delta >= 0 ? -1 : 0;
  }
  index = (index + delta) % size;
  if (index < 0) {
    index += size;
  }
  const provider::ModelInfo* item = cycle[static_cast<std::size_t>(index)];
  const std::string pattern = item->provider + "/" + item->id;
  if (item->provider == runtime_.model.provider && item->id == runtime_.model.id) {
    return;
  }
  auto switched = runtime_.switch_model(pattern, "", loop_.options());
  if (switched) {
    loop_.cancel_cache_warming();
    model_ = switched->id;
  } else {
    emit_line(paint("\u2717 " + switched.error().message, c_error()));
  }
}

void App::apply_thinking_level(const std::string& raw) {
  std::string level = lower_copy(raw);
  if (!is_thinking_level(level)) {
    return;
  }
  if (level == "off") {
    loop_.options().thinking = false;
    loop_.options().thinking_level = "off";
  } else {
    loop_.options().thinking = true;
    loop_.options().thinking_level = level;
    loop_.options().effort = provider_effort(level);
  }
  session_.append_thinking_level(level);
  emit_line(paint("\u2713 thinking \u2192 " + level, c_success()));
}

void App::cycle_thinking(int delta) {
  static constexpr const char* kLevels[] = {"off",    "minimal", "low",  "medium",
                                            "high",   "xhigh",   "max"};
  constexpr int kCount = static_cast<int>(sizeof(kLevels) / sizeof(kLevels[0]));
  const std::string current =
      loop_.options().thinking ? loop_.options().thinking_level : std::string{"off"};
  int index = 0;
  for (int i = 0; i < kCount; ++i) {
    if (current == kLevels[i]) {
      index = i;
      break;
    }
  }
  index = (index + delta % kCount + kCount) % kCount;
  apply_thinking_level(kLevels[index]);
}

void App::toggle_thinking() {
  hide_thinking_ = !hide_thinking_;
  if (hide_thinking_) {
    flush_thinking(true);
    thinking_pending_.clear();
  }
  emit_line(paint(std::string{"\u00b7 thinking "} + (hide_thinking_ ? "hidden" : "visible"),
                  c_dim()));
  ensure_blank_line();
  draw_footer();
}

void App::handle_ctrl_c() {
  const auto now = std::chrono::steady_clock::now();
  if (last_ctrl_c_valid_ && now - last_ctrl_c_ < std::chrono::milliseconds(500)) {
    quit_ = true;
    return;
  }
  last_ctrl_c_ = now;
  last_ctrl_c_valid_ = true;
  {
    std::lock_guard lock(io_);
    editor_.clear();
    pickers_.completion = CompletionState{};
  }
  if (running_ && steerable_.load(std::memory_order_relaxed)) {
    steering_active_.store(true, std::memory_order_relaxed);
  }
  draw_footer();
}

std::size_t App::restore_queue_to_editor() {
  agent::QueuedMessages queued = loop_.clear_queue();
  std::vector<std::string> messages;
  messages.reserve(queued.steering.size() + queued.follow_up.size());
  for (auto& text : queued.steering) {
    messages.push_back(std::move(text));
  }
  for (auto& text : queued.follow_up) {
    messages.push_back(std::move(text));
  }
  if (messages.empty()) {
    return 0;
  }

  std::string current;
  {
    std::lock_guard lock(io_);
    current = editor_.text();
  }
  std::string combined;
  for (const auto& text : messages) {
    if (!combined.empty()) {
      combined += "\n\n";
    }
    combined += text;
  }
  if (!current.empty()) {
    if (!combined.empty()) {
      combined += "\n\n";
    }
    combined += current;
  }
  {
    std::lock_guard lock(io_);
    const std::size_t cursor = combined.size();
    editor_.set_text(std::move(combined), cursor);
    refresh_completion();
  }
  steering_active_.store(true, std::memory_order_relaxed);
  return messages.size();
}

void App::dequeue_queued() {
  const std::size_t count = restore_queue_to_editor();
  if (count == 0) {
    emit_line(paint("\u00b7 没有排队消息", c_dim()));
    ensure_blank_line();
    draw_footer();
    return;
  }
  emit_line(paint("\u00b7 已取回 " + std::to_string(count) + " 条排队消息", c_dim()));
  draw_footer();
}

void App::submit_follow_up() {
  std::string text;
  {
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
  loop_.follow_up(std::move(payload));
  emit_line(paint(" \u21b3 queued follow-up: " +
                      clip(one_line(trimmed), usable_width() > 16 ? usable_width() - 20 : 4),
                  c_dim()));
  steering_active_.store(true, std::memory_order_relaxed);
  draw_footer();
}

void App::suspend() {
  if (running_) {
    emit_line(paint("\u00b7 运行中请先中止再挂起", c_dim()));
    ensure_blank_line();
    draw_footer();
    return;
  }
  enable_keyboard_protocol(false);
  if (fullscreen_) {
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

  // raw 模式禁用了 ISIG，Ctrl-Z 不会自动产生信号；主动停止自己。
  ::raise(SIGTSTP);

  std::string error;
  if (!terminal_.enable(error)) {
    std::fprintf(stderr, "pith: %s\n", error.c_str());
    quit_ = true;
    return;
  }
  if (fullscreen_) {
    std::cout << "\x1b[?1049h\x1b[2J\x1b[H\x1b[?1000h\x1b[?1002h\x1b[?1006h\x1b[?2004h" << std::flush;
  } else {
    std::cout << "\x1b[?2004h" << std::flush;
  }
  enable_keyboard_protocol(true);
  last_ctrl_c_valid_ = false;
  draw_footer();
}

void App::open_session_picker() {
  pickers_.completion = CompletionState{};
  pickers_.model.active = false;
  const auto session_dir = runtime_.options.session_dir.empty() ? runtime_.agent_dir / "sessions"
                                                                : runtime_.options.session_dir;
  auto sessions = config::list_sessions(session_dir, runtime_.cwd);
  std::reverse(sessions.begin(), sessions.end());
  pickers_.session.query.clear();
  pickers_.session.all_items.clear();
  pickers_.session.show_path = false;
  pickers_.session.sort_by_name = false;
  pickers_.session.renaming = false;
  pickers_.session.rename_buffer.clear();
  pickers_.session.pending_delete.clear();
  pickers_.session.all_items.reserve(sessions.size());
  for (const auto& path : sessions) {
    pickers_.session.all_items.push_back(
        SessionPickerItem{path, session::Session::read_session_name(path).value_or("")});
  }
  pickers_.session.items = pickers_.session.all_items;
  pickers_.session.selected = 0;
  for (std::size_t i = 0; i < pickers_.session.items.size(); ++i) {
    if (pickers_.session.items[i].path == runtime_.session_path) {
      pickers_.session.selected = i;
      break;
    }
  }
  pickers_.session.active = !pickers_.session.items.empty();
  if (!pickers_.session.active) {
    emit_line(paint("当前目录没有可恢复的会话", c_dim()));
  }
}

void App::update_session_filter() { pi::tui::update_session_filter(pickers_.session); }

void App::commit_session_rename() {
  if (pickers_.session.items.empty()) {
    pickers_.session.renaming = false;
    return;
  }
  const std::filesystem::path path = pickers_.session.items[pickers_.session.selected].path;
  const std::string name = trim_copy(pickers_.session.rename_buffer);
  try {
    auto target = session::Session::load(path);
    target.append_session_info(name);
  } catch (const std::exception& e) {
    emit_line(paint("\u2717 重命名失败: " + std::string{e.what()}, c_error()));
    ensure_blank_line();
    pickers_.session.renaming = false;
    draw_footer();
    return;
  }
  for (auto& item : pickers_.session.all_items) {
    if (item.path == path) {
      item.name = name;
    }
  }
  pickers_.session.renaming = false;
  pickers_.session.rename_buffer.clear();
  update_session_filter();
  emit_line(paint("\u2713 session name \u2192 " + (name.empty() ? "(cleared)" : name), c_success()));
  draw_footer();
}

void App::delete_selected_session() {
  if (pickers_.session.items.empty()) {
    return;
  }
  const std::filesystem::path path = pickers_.session.items[pickers_.session.selected].path;
  if (path == runtime_.session_path) {
    emit_line(paint("\u2717 不能删除当前会话", c_error()));
    ensure_blank_line();
    draw_footer();
    return;
  }
  if (pickers_.session.pending_delete != path.native()) {
    pickers_.session.pending_delete = path.native();
    emit_line(paint("\u00b7 再按一次 Ctrl-D 删除 " + path.filename().native(), c_warning()));
    draw_footer();
    return;
  }
  std::error_code ec;
  if (!std::filesystem::remove(path, ec) || ec) {
    emit_line(paint("\u2717 删除失败: " + ec.message(), c_error()));
  } else {
    emit_line(paint("\u2713 已删除 " + path.filename().native(), c_success()));
  }
  pickers_.session.pending_delete.clear();
  pickers_.session.all_items.erase(
      std::remove_if(pickers_.session.all_items.begin(), pickers_.session.all_items.end(),
                     [&](const SessionPickerItem& item) { return item.path == path; }),
      pickers_.session.all_items.end());
  update_session_filter();
  if (pickers_.session.selected >= pickers_.session.items.size() && !pickers_.session.items.empty()) {
    pickers_.session.selected = pickers_.session.items.size() - 1;
  }
  draw_footer();
}

void App::move_session_picker(int delta) { move_selection(pickers_.session.selected, pickers_.session.items.size(), delta); }

void App::apply_session_picker() {
  if (!pickers_.session.active || pickers_.session.items.empty()) {
    return;
  }
  resume_path_ = pickers_.session.items[pickers_.session.selected].path;
  session_action_ = SessionAction::Resume;
  pickers_.session.active = false;
  quit_ = true;
}

void App::open_tree_picker() {
  pickers_.completion = CompletionState{};
  pickers_.model.active = false;
  pickers_.session.active = false;

  const auto& entries = session_.entries();
  pickers_.tree.labels.clear();
  pickers_.tree.label_timestamps.clear();
  for (const auto& entry : entries) {
    if (!entry.is("label")) {
      continue;
    }
    const std::string target = entry.raw().value("targetId", "");
    const std::string label = entry.raw().value("label", "");
    if (target.empty()) {
      continue;
    }
    if (label.empty()) {
      pickers_.tree.labels.erase(target);
      pickers_.tree.label_timestamps.erase(target);
    } else {
      pickers_.tree.labels[target] = label;
      pickers_.tree.label_timestamps[target] = entry.raw().value("timestamp", "");
    }
  }
  std::unordered_map<std::string, std::size_t> index;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    index.emplace(std::string{entries[i].id()}, i);
  }

  pickers_.tree.query.clear();
  pickers_.tree.all_items.clear();
  pickers_.tree.all_items.reserve(entries.size());
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto& entry = entries[i];
    if (entry.is("label")) {
      continue;
    }
    std::size_t depth = 0;
    auto parent = entry.parent_id();
    while (parent && index.contains(std::string{*parent}) && depth < 64) {
      ++depth;
      parent = entries[index[std::string{*parent}]].parent_id();
    }

    std::string preview;
    if (entry.is_message()) {
      preview = entry.message().role().empty() ? "" : std::string{entry.message().role()};
      const std::string text = entry.message().text();
      if (!text.empty()) {
        preview += "  " + clip(one_line(text), 50);
      }
    } else if (entry.is("compaction")) {
      preview = "compaction  " + clip(one_line(entry.raw().value("summary", "")), 50);
    } else if (entry.is("branch_summary")) {
      preview = "branch summary  " + clip(one_line(entry.raw().value("summary", "")), 50);
    } else if (entry.is("session_info")) {
      preview = "session name  " + clip(one_line(entry.raw().value("name", "")), 50);
    } else {
      preview = std::string{entry.type()};
    }
    pickers_.tree.all_items.push_back(
        TreePickerItem{std::string{entry.id()}, depth, std::move(preview), false,
                       entry.is_message() && entry.message().role() == "toolResult",
                       entry.is_message() && entry.message().role() == "user"});
  }
  for (std::size_t i = 0; i < pickers_.tree.all_items.size(); ++i) {
    pickers_.tree.all_items[i].has_children =
        i + 1 < pickers_.tree.all_items.size() &&
        pickers_.tree.all_items[i + 1].depth > pickers_.tree.all_items[i].depth;
  }
  pickers_.tree.collapsed.clear();
  pickers_.tree.filter = TreePicker::Filter::All;
  pickers_.tree.show_label_time = false;
  pickers_.tree.labeling = false;
  pickers_.tree.label_buffer.clear();
  pickers_.tree.label_target.clear();
  pickers_.tree.items = pickers_.tree.all_items;

  pickers_.tree.selected = 0;
  if (const auto leaf = session_.active_leaf()) {
    for (std::size_t i = 0; i < pickers_.tree.items.size(); ++i) {
      if (pickers_.tree.items[i].id == *leaf) {
        pickers_.tree.selected = i;
        break;
      }
    }
  }
  pickers_.tree.active = !pickers_.tree.items.empty();
  if (!pickers_.tree.active) {
    emit_line(paint("会话树为空", c_dim()));
  }
}

void App::update_tree_filter() { pi::tui::update_tree_filter(pickers_.tree); }

void App::rebuild_tree_visible() { pi::tui::rebuild_tree_visible(pickers_.tree); }

void App::commit_tree_label() {
  const std::string target = pickers_.tree.label_target;
  const std::string label = trim_copy(pickers_.tree.label_buffer);
  pickers_.tree.labeling = false;
  pickers_.tree.label_buffer.clear();
  pickers_.tree.label_target.clear();
  if (target.empty()) {
    draw_footer();
    return;
  }
  try {
    session_.append(provider::Json{
        {"type", "label"}, {"targetId", target}, {"label", label}});
  } catch (const std::exception& e) {
    emit_line(paint("\u2717 标签保存失败: " + std::string{e.what()}, c_error()));
    ensure_blank_line();
    draw_footer();
    return;
  }
  if (label.empty()) {
    pickers_.tree.labels.erase(target);
  } else {
    pickers_.tree.labels[target] = label;
  }
  draw_footer();
}

void App::open_settings() {
  pickers_.completion = CompletionState{};
  pickers_.model.active = false;
  pickers_.session.active = false;
  pickers_.tree.active = false;
  pickers_.settings.items.clear();

  const auto index_of = [](const std::vector<std::string>& values, const std::string& value) {
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (values[i] == value) {
        return i;
      }
    }
    return std::size_t{0};
  };

  const std::vector<std::string> thinking_levels = {"off",    "minimal", "low",  "medium",
                                                    "high",   "xhigh",   "max"};
  const std::string thinking = loop_.options().thinking ? loop_.options().thinking_level : "off";
  pickers_.settings.items.push_back(
      SettingItem{"thinking", "Thinking level", thinking_levels, index_of(thinking_levels, thinking)});
  pickers_.settings.items.push_back(SettingItem{"thinking-visible", "Thinking output",
                                               {"visible", "hidden"},
                                               static_cast<std::size_t>(hide_thinking_ ? 1 : 0)});
  pickers_.settings.items.push_back(SettingItem{"inline-images", "Inline images",
                                               {"visible", "hidden"},
                                               static_cast<std::size_t>(show_images_ ? 0 : 1)});
  pickers_.settings.items.push_back(
      SettingItem{"auto-compact", "Auto compaction", {"on", "off"},
                  static_cast<std::size_t>(loop_.options().compaction.enabled ? 0 : 1)});
  pickers_.settings.items.push_back(
      SettingItem{"steering-mode", "Steering mode", {"one-at-a-time", "all"},
                  static_cast<std::size_t>(loop_.steering_mode() == agent::QueueMode::All ? 1 : 0)});
  pickers_.settings.items.push_back(
      SettingItem{"follow-up-mode", "Follow-up mode", {"one-at-a-time", "all"},
                  static_cast<std::size_t>(loop_.follow_up_mode() == agent::QueueMode::All ? 1 : 0)});
  pickers_.settings.items.push_back(
      SettingItem{"tui-mode", "TUI mode", {"fullscreen", "regular"},
                  static_cast<std::size_t>(fullscreen_ ? 0 : 1)});
  pickers_.settings.selected = 0;
  pickers_.settings.active = true;
}

void App::move_settings(int delta) { move_selection(pickers_.settings.selected, pickers_.settings.items.size(), delta); }

void App::apply_setting(bool forward) {
  if (pickers_.settings.items.empty()) {
    return;
  }
  SettingItem& item = pickers_.settings.items[pickers_.settings.selected];
  if (item.values.empty()) {
    return;
  }
  const std::size_t count = item.values.size();
  item.index = forward ? (item.index + 1) % count : (item.index + count - 1) % count;
  const std::string value = item.values[item.index];

  const auto save = [&](std::string_view key, const provider::Json& json_value) {
    const auto result = context::save_setting(runtime_.agent_dir, key, json_value);
    if (!result) {
      emit_line(paint("\u2717 " + result.error().message, c_error()));
    }
  };

  if (item.key == "thinking") {
    apply_thinking_level(value);
    save("defaultThinkingLevel", provider::Json(value));
  } else if (item.key == "thinking-visible") {
    hide_thinking_ = value == "hidden";
    if (hide_thinking_) {
      flush_thinking(true);
      thinking_pending_.clear();
    }
    save("hideThinkingBlock", provider::Json(hide_thinking_));
  } else if (item.key == "steering-mode") {
    loop_.set_steering_mode(agent::queue_mode_from_string(value));
    save("steeringMode", provider::Json(value));
  } else if (item.key == "follow-up-mode") {
    loop_.set_follow_up_mode(agent::queue_mode_from_string(value));
    save("followUpMode", provider::Json(value));
  } else if (item.key == "inline-images") {
    show_images_ = value == "visible";
    save("showImages", provider::Json(show_images_));
  } else if (item.key == "auto-compact") {
    const bool enabled = value == "on";
    loop_.options().compaction.enabled = enabled;
    save("compaction.enabled", provider::Json(enabled));
  } else if (item.key == "tui-mode") {
    save("tuiMode", provider::Json(value));
    emit_line(paint("\u2713 TUI mode \u2192 " + value + "（重启后生效）", c_success()));
  }
  draw_footer();
}

void App::open_scoped_models() {
  pickers_.completion = CompletionState{};
  pickers_.model.active = false;
  pickers_.session.active = false;
  pickers_.tree.active = false;
  pickers_.settings.active = false;
  pickers_.scoped_models.items.clear();
  for (const auto* info : runtime_.registry.search("")) {
    bool enabled = runtime_.model_cycle.empty();
    for (const auto* item : runtime_.model_cycle) {
      if (item->provider == info->provider && item->id == info->id) {
        enabled = true;
        break;
      }
    }
    pickers_.scoped_models.items.push_back(ScopedModelItem{info, enabled});
  }
  pickers_.scoped_models.selected = 0;
  for (std::size_t i = 0; i < pickers_.scoped_models.items.size(); ++i) {
    const auto* info = pickers_.scoped_models.items[i].info;
    if (info->provider == runtime_.model.provider && info->id == runtime_.model.id) {
      pickers_.scoped_models.selected = i;
      break;
    }
  }
  pickers_.scoped_models.active = !pickers_.scoped_models.items.empty();
}

void App::move_scoped_models(int delta) { move_selection(pickers_.scoped_models.selected, pickers_.scoped_models.items.size(), delta); }

void App::toggle_scoped_model() {
  if (pickers_.scoped_models.items.empty()) {
    return;
  }
  auto& item = pickers_.scoped_models.items[pickers_.scoped_models.selected];
  item.enabled = !item.enabled;
}

void App::save_scoped_models() {
  provider::Json patterns = provider::Json::array();
  std::vector<const provider::ModelInfo*> selected;
  for (const auto& item : pickers_.scoped_models.items) {
    if (!item.enabled) {
      continue;
    }
    selected.push_back(item.info);
    patterns.push_back(item.info->provider + "/" + item.info->id);
  }
  if (selected.empty()) {
    emit_line(paint("\u2717 至少保留一个模型用于 Ctrl+P", c_error()));
    ensure_blank_line();
    draw_footer();
    return;
  }
  runtime_.model_cycle = std::move(selected);
  const auto saved = context::save_setting(runtime_.agent_dir, "models", patterns);
  if (!saved) {
    emit_line(paint("\u2717 " + saved.error().message, c_error()));
  } else {
    emit_line(paint("\u2713 Ctrl+P cycle: " + std::to_string(patterns.size()) + " model(s)",
                    c_success()));
  }
  pickers_.scoped_models.active = false;
  ensure_blank_line();
  draw_footer();
}

void App::open_login() {
  pickers_.completion = CompletionState{};
  pickers_.model.active = false;
  pickers_.session.active = false;
  pickers_.tree.active = false;
  pickers_.settings.active = false;
  pickers_.scoped_models.active = false;
  pickers_.login.providers.clear();
  for (const auto* info : runtime_.registry.search("")) {
    if (std::find(pickers_.login.providers.begin(), pickers_.login.providers.end(), info->provider) ==
        pickers_.login.providers.end()) {
      pickers_.login.providers.push_back(info->provider);
    }
  }
  for (const auto& provider : auth::list_auth_providers(runtime_.agent_dir)) {
    if (std::find(pickers_.login.providers.begin(), pickers_.login.providers.end(), provider) ==
        pickers_.login.providers.end()) {
      pickers_.login.providers.push_back(provider);
    }
  }
  if (std::find(pickers_.login.providers.begin(), pickers_.login.providers.end(),
                runtime_.model.provider) == pickers_.login.providers.end()) {
    pickers_.login.providers.push_back(runtime_.model.provider);
  }
  if (std::find(pickers_.login.providers.begin(), pickers_.login.providers.end(),
                "github-copilot") == pickers_.login.providers.end()) {
    pickers_.login.providers.push_back("github-copilot");
  }
  std::sort(pickers_.login.providers.begin(), pickers_.login.providers.end());
  pickers_.login.selected = 0;
  for (std::size_t i = 0; i < pickers_.login.providers.size(); ++i) {
    if (pickers_.login.providers[i] == runtime_.model.provider) {
      pickers_.login.selected = i;
      break;
    }
  }
  pickers_.login.entering_key = false;
  pickers_.login.key.clear();
  pickers_.login.active = !pickers_.login.providers.empty();
}

void App::move_login(int delta) { move_selection(pickers_.login.selected, pickers_.login.providers.size(), delta); }

void App::begin_login_key() {
  if (pickers_.login.providers.empty()) {
    return;
  }
  pickers_.login.provider = pickers_.login.providers[pickers_.login.selected];
  if (pickers_.login.provider == "github-copilot" || pickers_.login.provider == "copilot") {
    emit_line(paint("\u00b7 github-copilot 需要设备码登录，请运行: pith auth login github-copilot",
                    c_dim()));
    ensure_blank_line();
    pickers_.login.active = false;
    draw_footer();
    return;
  }
  pickers_.login.entering_key = true;
  pickers_.login.key.clear();
}

void App::save_login_key() {
  if (pickers_.login.provider.empty() || pickers_.login.key.empty()) {
    emit_line(paint("\u2717 API key 为空", c_error()));
    ensure_blank_line();
    draw_footer();
    return;
  }
  const auto saved = auth::save_auth_api_key(runtime_.agent_dir, pickers_.login.provider,
                                             pickers_.login.key);
  if (!saved) {
    emit_line(paint("\u2717 保存失败: " + saved.error().message, c_error()));
  } else {
    emit_line(paint("\u2713 已保存 " + pickers_.login.provider +
                        " API key；执行 /reload 或重启后生效",
                    c_success()));
  }
  pickers_.login.key.clear();
  pickers_.login.entering_key = false;
  pickers_.login.active = false;
  ensure_blank_line();
  draw_footer();
}

void App::logout_provider(const std::string& provider) {
  const auto removed = auth::remove_auth_provider(runtime_.agent_dir, provider);
  if (!removed) {
    emit_line(paint("\u2717 移除失败: " + removed.error().message, c_error()));
  } else {
    emit_line(paint("\u2713 已移除 " + provider + " 凭据；执行 /reload 或重启后生效",
                    c_success()));
  }
  ensure_blank_line();
  draw_footer();
}

void App::move_tree_picker(int delta) { move_selection(pickers_.tree.selected, pickers_.tree.items.size(), delta); }

void App::apply_tree_picker(bool summarize) {
  if (!pickers_.tree.active || pickers_.tree.items.empty()) {
    return;
  }
  const std::string target = pickers_.tree.items[pickers_.tree.selected].id;
  pickers_.tree.active = false;
  if (const auto leaf = session_.active_leaf(); leaf && *leaf == target) {
    draw_footer();
    return;
  }

  running_ = true;
  steerable_.store(false, std::memory_order_relaxed);
  steering_active_.store(false, std::memory_order_relaxed);
  abort_notified_ = false;
  shell_abort_.store(false, std::memory_order_relaxed);
  if (worker_.joinable()) {
    worker_.join();
  }
  show_working();
  worker_ = std::thread([this, target, summarize] { run_branch_switch(target, summarize); });
}

void App::run_branch_switch(std::string target_id, bool summarize) {
  const auto current_leaf = session_.active_leaf();
  const std::string from_id = current_leaf ? std::string{*current_leaf} : "root";
  const auto current_branch =
      current_leaf ? session_.branch(*current_leaf) : std::vector<const session::Entry*>{};
  const auto target_branch = session_.branch(target_id);

  std::size_t common = 0;
  while (common < current_branch.size() && common < target_branch.size() &&
         std::string_view{current_branch[common]->id()} ==
             std::string_view{target_branch[common]->id()}) {
    ++common;
  }

  std::vector<const session::Entry*> abandoned;
  abandoned.reserve(current_branch.size() - common);
  for (std::size_t i = common; i < current_branch.size(); ++i) {
    abandoned.push_back(current_branch[i]);
  }

  context::BranchSummaryResult summary;
  if (summarize && !abandoned.empty()) {
    summary = context::summarize_branch(*runtime_.provider, abandoned, &shell_abort_,
                                        loop_.options().compaction.cost_rates);
  }

  if (summary.aborted || shell_abort_.load(std::memory_order_relaxed)) {
    ensure_newline();
    emit_line(paint("\u25a0 Branch switch aborted", c_warning()));
  } else {
    try {
      session_.append_branch_summary(summary.summarized ? summary.summary : std::string{}, from_id,
                                     target_id, summary.usage);
      if (summary.summarized) {
        emit_line(paint("\u2713 Branch switched (summary saved)", c_success()));
        emit_line(paint("  " + clip(one_line(summary.summary), 160), c_dim()));
      } else {
        emit_line(paint("\u2713 Branch switched", c_success()));
        if (!summary.error.empty()) {
          emit_line(paint("\u00b7 " + summary.error, c_dim()));
        }
      }
      ensure_blank_line();
    } catch (const std::exception& e) {
      emit_line(paint("\u2717 Branch switch failed: " + std::string{e.what()}, c_error()));
      ensure_blank_line();
    }
  }

  {
    std::lock_guard lock(io_);
    clear_working_locked();
  }
  running_ = false;
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();
}


} // namespace pi::tui
