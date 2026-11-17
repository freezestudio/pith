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
    completion_ = CompletionState{};
    return;
  }
  completion_ = std::move(*state);
}

void App::move_completion(int delta) {
  if (completion_.items.empty()) {
    return;
  }
  const auto size = static_cast<long long>(completion_.items.size());
  auto index = static_cast<long long>(completion_.selected) + delta;
  if (index < 0) {
    index = size - 1;
  } else if (index >= size) {
    index = 0;
  }
  completion_.selected = static_cast<std::size_t>(index);
}

bool App::apply_selected_completion() {
  if (completion_.items.empty()) {
    return false;
  }
  completion_.selected = std::min(completion_.selected, completion_.items.size() - 1);
  const CompletionItem item = completion_.items[completion_.selected];
  std::size_t new_cursor = editor_.cursor();
  const std::string current = editor_.text();
  std::string updated = apply_completion(current, editor_.cursor(), completion_, item, new_cursor);
  editor_.set_text(std::move(updated), new_cursor);
  refresh_completion();
  return true;
}

void App::open_model_picker() {
  completion_ = CompletionState{};
  model_picker_.query.clear();
  model_picker_.all_items = runtime_.registry.search("");
  model_picker_.items = model_picker_.all_items;
  model_picker_.selected = 0;
  for (std::size_t i = 0; i < model_picker_.items.size(); ++i) {
    const auto* item = model_picker_.items[i];
    if (item->provider == runtime_.model.provider && item->id == runtime_.model.id) {
      model_picker_.selected = i;
      break;
    }
  }
  model_picker_.active = !model_picker_.items.empty();
}

void App::update_model_filter() {
  if (model_picker_.query.empty()) {
    model_picker_.items = model_picker_.all_items;
  } else {
    model_picker_.items = runtime_.registry.search(model_picker_.query);
  }
  model_picker_.selected = 0;
  model_picker_.active = !model_picker_.all_items.empty();
}

void App::move_model_picker(int delta) {
  if (model_picker_.items.empty()) {
    return;
  }
  const auto size = static_cast<long long>(model_picker_.items.size());
  auto index = static_cast<long long>(model_picker_.selected) + delta;
  if (index < 0) {
    index = size - 1;
  } else if (index >= size) {
    index = 0;
  }
  model_picker_.selected = static_cast<std::size_t>(index);
}

void App::apply_model_picker() {
  if (!model_picker_.active || model_picker_.items.empty()) {
    return;
  }
  const provider::ModelInfo* item = model_picker_.items[model_picker_.selected];
  const std::string pattern = item->provider + "/" + item->id;
  provider::ModelInfo selected;
  std::string error;
  model_picker_.active = false;
  if (runtime_.switch_model(pattern, "", loop_.options(), selected, error)) {
    loop_.cancel_cache_warming();
    model_ = selected.id;
    emit_line(paint("\u2713 model \u2192 " + selected.provider + "/" + selected.id, c_success()));
  } else {
    emit_line(paint("\u2717 " + error, c_error()));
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
  provider::ModelInfo selected;
  std::string error;
  if (runtime_.switch_model(pattern, "", loop_.options(), selected, error)) {
    loop_.cancel_cache_warming();
    model_ = selected.id;
  } else {
    emit_line(paint("\u2717 " + error, c_error()));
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
    completion_ = CompletionState{};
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
    if (!fullscreen_images_.empty()) {
      std::cout << kitty_delete_all_sequence();
      for (auto& image : fullscreen_images_) {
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
  completion_ = CompletionState{};
  model_picker_.active = false;
  const auto session_dir = runtime_.options.session_dir.empty() ? runtime_.agent_dir / "sessions"
                                                                : runtime_.options.session_dir;
  auto sessions = config::list_sessions(session_dir, runtime_.cwd);
  std::reverse(sessions.begin(), sessions.end());
  session_picker_.query.clear();
  session_picker_.all_items.clear();
  session_picker_.show_path = false;
  session_picker_.sort_by_name = false;
  session_picker_.renaming = false;
  session_picker_.rename_buffer.clear();
  session_picker_.pending_delete.clear();
  session_picker_.all_items.reserve(sessions.size());
  for (const auto& path : sessions) {
    session_picker_.all_items.push_back(
        SessionPickerItem{path, session::Session::read_session_name(path).value_or("")});
  }
  session_picker_.items = session_picker_.all_items;
  session_picker_.selected = 0;
  for (std::size_t i = 0; i < session_picker_.items.size(); ++i) {
    if (session_picker_.items[i].path == runtime_.session_path) {
      session_picker_.selected = i;
      break;
    }
  }
  session_picker_.active = !session_picker_.items.empty();
  if (!session_picker_.active) {
    emit_line(paint("当前目录没有可恢复的会话", c_dim()));
  }
}

void App::update_session_filter() {
  session_picker_.items.clear();
  const std::string query = lower_copy(session_picker_.query);
  for (const auto& item : session_picker_.all_items) {
    if (query.empty()) {
      session_picker_.items.push_back(item);
      continue;
    }
    const std::string name = lower_copy(item.name);
    const std::string path = lower_copy(item.path.native());
    if (name.find(query) != std::string::npos || path.find(query) != std::string::npos) {
      session_picker_.items.push_back(item);
    }
  }
  if (session_picker_.sort_by_name) {
    std::stable_sort(session_picker_.items.begin(), session_picker_.items.end(),
                     [](const SessionPickerItem& a, const SessionPickerItem& b) {
                       const std::string left = lower_copy(a.name.empty() ? a.path.filename().native()
                                                                          : a.name);
                       const std::string right = lower_copy(b.name.empty() ? b.path.filename().native()
                                                                           : b.name);
                       return left < right;
                     });
  }
  session_picker_.selected = 0;
  session_picker_.active = !session_picker_.all_items.empty();
}

void App::commit_session_rename() {
  if (session_picker_.items.empty()) {
    session_picker_.renaming = false;
    return;
  }
  const std::filesystem::path path = session_picker_.items[session_picker_.selected].path;
  const std::string name = trim_copy(session_picker_.rename_buffer);
  try {
    auto target = session::Session::load(path);
    target.append_session_info(name);
  } catch (const std::exception& e) {
    emit_line(paint("\u2717 重命名失败: " + std::string{e.what()}, c_error()));
    ensure_blank_line();
    session_picker_.renaming = false;
    draw_footer();
    return;
  }
  for (auto& item : session_picker_.all_items) {
    if (item.path == path) {
      item.name = name;
    }
  }
  session_picker_.renaming = false;
  session_picker_.rename_buffer.clear();
  update_session_filter();
  emit_line(paint("\u2713 session name \u2192 " + (name.empty() ? "(cleared)" : name), c_success()));
  draw_footer();
}

void App::delete_selected_session() {
  if (session_picker_.items.empty()) {
    return;
  }
  const std::filesystem::path path = session_picker_.items[session_picker_.selected].path;
  if (path == runtime_.session_path) {
    emit_line(paint("\u2717 不能删除当前会话", c_error()));
    ensure_blank_line();
    draw_footer();
    return;
  }
  if (session_picker_.pending_delete != path.native()) {
    session_picker_.pending_delete = path.native();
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
  session_picker_.pending_delete.clear();
  session_picker_.all_items.erase(
      std::remove_if(session_picker_.all_items.begin(), session_picker_.all_items.end(),
                     [&](const SessionPickerItem& item) { return item.path == path; }),
      session_picker_.all_items.end());
  update_session_filter();
  if (session_picker_.selected >= session_picker_.items.size() && !session_picker_.items.empty()) {
    session_picker_.selected = session_picker_.items.size() - 1;
  }
  draw_footer();
}

void App::move_session_picker(int delta) {
  if (session_picker_.items.empty()) {
    return;
  }
  const auto size = static_cast<long long>(session_picker_.items.size());
  auto index = static_cast<long long>(session_picker_.selected) + delta;
  if (index < 0) {
    index = size - 1;
  } else if (index >= size) {
    index = 0;
  }
  session_picker_.selected = static_cast<std::size_t>(index);
}

void App::apply_session_picker() {
  if (!session_picker_.active || session_picker_.items.empty()) {
    return;
  }
  resume_path_ = session_picker_.items[session_picker_.selected].path;
  session_action_ = SessionAction::Resume;
  session_picker_.active = false;
  quit_ = true;
}

void App::open_tree_picker() {
  completion_ = CompletionState{};
  model_picker_.active = false;
  session_picker_.active = false;

  const auto& entries = session_.entries();
  tree_picker_.labels.clear();
  tree_picker_.label_timestamps.clear();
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
      tree_picker_.labels.erase(target);
      tree_picker_.label_timestamps.erase(target);
    } else {
      tree_picker_.labels[target] = label;
      tree_picker_.label_timestamps[target] = entry.raw().value("timestamp", "");
    }
  }
  std::unordered_map<std::string, std::size_t> index;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    index.emplace(std::string{entries[i].id()}, i);
  }

  tree_picker_.query.clear();
  tree_picker_.all_items.clear();
  tree_picker_.all_items.reserve(entries.size());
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
    tree_picker_.all_items.push_back(
        TreePickerItem{std::string{entry.id()}, depth, std::move(preview), false,
                       entry.is_message() && entry.message().role() == "toolResult",
                       entry.is_message() && entry.message().role() == "user"});
  }
  for (std::size_t i = 0; i < tree_picker_.all_items.size(); ++i) {
    tree_picker_.all_items[i].has_children =
        i + 1 < tree_picker_.all_items.size() &&
        tree_picker_.all_items[i + 1].depth > tree_picker_.all_items[i].depth;
  }
  tree_picker_.collapsed.clear();
  tree_picker_.filter = TreePicker::Filter::All;
  tree_picker_.show_label_time = false;
  tree_picker_.labeling = false;
  tree_picker_.label_buffer.clear();
  tree_picker_.label_target.clear();
  tree_picker_.items = tree_picker_.all_items;

  tree_picker_.selected = 0;
  if (const auto leaf = session_.active_leaf()) {
    for (std::size_t i = 0; i < tree_picker_.items.size(); ++i) {
      if (tree_picker_.items[i].id == *leaf) {
        tree_picker_.selected = i;
        break;
      }
    }
  }
  tree_picker_.active = !tree_picker_.items.empty();
  if (!tree_picker_.active) {
    emit_line(paint("会话树为空", c_dim()));
  }
}

void App::update_tree_filter() {
  if (tree_picker_.query.empty()) {
    rebuild_tree_visible();
    return;
  }
  tree_picker_.items.clear();
  const std::string query = lower_copy(tree_picker_.query);
  for (const auto& item : tree_picker_.all_items) {
    const bool visible =
        tree_picker_.filter == TreePicker::Filter::All ||
        (tree_picker_.filter == TreePicker::Filter::NoTools && !item.is_tool) ||
        (tree_picker_.filter == TreePicker::Filter::UserOnly && item.is_user) ||
        (tree_picker_.filter == TreePicker::Filter::LabeledOnly &&
         tree_picker_.labels.contains(item.id));
    if (!visible) {
      continue;
    }
    if (lower_copy(item.id).find(query) != std::string::npos ||
        lower_copy(item.preview).find(query) != std::string::npos) {
      tree_picker_.items.push_back(item);
    }
  }
  tree_picker_.selected = 0;
  tree_picker_.active = !tree_picker_.all_items.empty();
}

void App::rebuild_tree_visible() {
  std::string selected_id;
  if (tree_picker_.selected < tree_picker_.items.size()) {
    selected_id = tree_picker_.items[tree_picker_.selected].id;
  }
  tree_picker_.items.clear();
  std::vector<std::size_t> collapsed_depths;
  for (const auto& item : tree_picker_.all_items) {
    const bool visible =
        tree_picker_.filter == TreePicker::Filter::All ||
        (tree_picker_.filter == TreePicker::Filter::NoTools && !item.is_tool) ||
        (tree_picker_.filter == TreePicker::Filter::UserOnly && item.is_user) ||
        (tree_picker_.filter == TreePicker::Filter::LabeledOnly &&
         tree_picker_.labels.contains(item.id));
    if (!visible) {
      continue;
    }
    while (!collapsed_depths.empty() && item.depth <= collapsed_depths.back()) {
      collapsed_depths.pop_back();
    }
    if (!collapsed_depths.empty()) {
      continue;
    }
    tree_picker_.items.push_back(item);
    if (tree_picker_.collapsed.contains(item.id)) {
      collapsed_depths.push_back(item.depth);
    }
  }
  tree_picker_.selected = 0;
  if (!selected_id.empty()) {
    for (std::size_t i = 0; i < tree_picker_.items.size(); ++i) {
      if (tree_picker_.items[i].id == selected_id) {
        tree_picker_.selected = i;
        break;
      }
    }
  }
  tree_picker_.active = !tree_picker_.all_items.empty();
}

void App::commit_tree_label() {
  const std::string target = tree_picker_.label_target;
  const std::string label = trim_copy(tree_picker_.label_buffer);
  tree_picker_.labeling = false;
  tree_picker_.label_buffer.clear();
  tree_picker_.label_target.clear();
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
    tree_picker_.labels.erase(target);
  } else {
    tree_picker_.labels[target] = label;
  }
  draw_footer();
}

void App::open_settings() {
  completion_ = CompletionState{};
  model_picker_.active = false;
  session_picker_.active = false;
  tree_picker_.active = false;
  settings_picker_.items.clear();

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
  settings_picker_.items.push_back(
      SettingItem{"thinking", "Thinking level", thinking_levels, index_of(thinking_levels, thinking)});
  settings_picker_.items.push_back(SettingItem{"thinking-visible", "Thinking output",
                                               {"visible", "hidden"},
                                               static_cast<std::size_t>(hide_thinking_ ? 1 : 0)});
  settings_picker_.items.push_back(SettingItem{"inline-images", "Inline images",
                                               {"visible", "hidden"},
                                               static_cast<std::size_t>(show_images_ ? 0 : 1)});
  settings_picker_.items.push_back(
      SettingItem{"auto-compact", "Auto compaction", {"on", "off"},
                  static_cast<std::size_t>(loop_.options().compaction.enabled ? 0 : 1)});
  settings_picker_.items.push_back(
      SettingItem{"steering-mode", "Steering mode", {"one-at-a-time", "all"},
                  static_cast<std::size_t>(loop_.steering_mode() == agent::QueueMode::All ? 1 : 0)});
  settings_picker_.items.push_back(
      SettingItem{"follow-up-mode", "Follow-up mode", {"one-at-a-time", "all"},
                  static_cast<std::size_t>(loop_.follow_up_mode() == agent::QueueMode::All ? 1 : 0)});
  settings_picker_.items.push_back(
      SettingItem{"tui-mode", "TUI mode", {"fullscreen", "regular"},
                  static_cast<std::size_t>(fullscreen_ ? 0 : 1)});
  settings_picker_.selected = 0;
  settings_picker_.active = true;
}

void App::move_settings(int delta) {
  if (settings_picker_.items.empty()) {
    return;
  }
  const auto size = static_cast<long long>(settings_picker_.items.size());
  auto index = static_cast<long long>(settings_picker_.selected) + delta;
  if (index < 0) {
    index = size - 1;
  } else if (index >= size) {
    index = 0;
  }
  settings_picker_.selected = static_cast<std::size_t>(index);
}

void App::apply_setting(bool forward) {
  if (settings_picker_.items.empty()) {
    return;
  }
  SettingItem& item = settings_picker_.items[settings_picker_.selected];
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
  completion_ = CompletionState{};
  model_picker_.active = false;
  session_picker_.active = false;
  tree_picker_.active = false;
  settings_picker_.active = false;
  scoped_models_picker_.items.clear();
  for (const auto* info : runtime_.registry.search("")) {
    bool enabled = runtime_.model_cycle.empty();
    for (const auto* item : runtime_.model_cycle) {
      if (item->provider == info->provider && item->id == info->id) {
        enabled = true;
        break;
      }
    }
    scoped_models_picker_.items.push_back(ScopedModelItem{info, enabled});
  }
  scoped_models_picker_.selected = 0;
  for (std::size_t i = 0; i < scoped_models_picker_.items.size(); ++i) {
    const auto* info = scoped_models_picker_.items[i].info;
    if (info->provider == runtime_.model.provider && info->id == runtime_.model.id) {
      scoped_models_picker_.selected = i;
      break;
    }
  }
  scoped_models_picker_.active = !scoped_models_picker_.items.empty();
}

void App::move_scoped_models(int delta) {
  if (scoped_models_picker_.items.empty()) {
    return;
  }
  const auto size = static_cast<long long>(scoped_models_picker_.items.size());
  auto index = static_cast<long long>(scoped_models_picker_.selected) + delta;
  if (index < 0) {
    index = size - 1;
  } else if (index >= size) {
    index = 0;
  }
  scoped_models_picker_.selected = static_cast<std::size_t>(index);
}

void App::toggle_scoped_model() {
  if (scoped_models_picker_.items.empty()) {
    return;
  }
  auto& item = scoped_models_picker_.items[scoped_models_picker_.selected];
  item.enabled = !item.enabled;
}

void App::save_scoped_models() {
  provider::Json patterns = provider::Json::array();
  std::vector<const provider::ModelInfo*> selected;
  for (const auto& item : scoped_models_picker_.items) {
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
  scoped_models_picker_.active = false;
  ensure_blank_line();
  draw_footer();
}

void App::open_login() {
  completion_ = CompletionState{};
  model_picker_.active = false;
  session_picker_.active = false;
  tree_picker_.active = false;
  settings_picker_.active = false;
  scoped_models_picker_.active = false;
  login_picker_.providers.clear();
  for (const auto* info : runtime_.registry.search("")) {
    if (std::find(login_picker_.providers.begin(), login_picker_.providers.end(), info->provider) ==
        login_picker_.providers.end()) {
      login_picker_.providers.push_back(info->provider);
    }
  }
  for (const auto& provider : auth::list_auth_providers(runtime_.agent_dir)) {
    if (std::find(login_picker_.providers.begin(), login_picker_.providers.end(), provider) ==
        login_picker_.providers.end()) {
      login_picker_.providers.push_back(provider);
    }
  }
  if (std::find(login_picker_.providers.begin(), login_picker_.providers.end(),
                runtime_.model.provider) == login_picker_.providers.end()) {
    login_picker_.providers.push_back(runtime_.model.provider);
  }
  if (std::find(login_picker_.providers.begin(), login_picker_.providers.end(),
                "github-copilot") == login_picker_.providers.end()) {
    login_picker_.providers.push_back("github-copilot");
  }
  std::sort(login_picker_.providers.begin(), login_picker_.providers.end());
  login_picker_.selected = 0;
  for (std::size_t i = 0; i < login_picker_.providers.size(); ++i) {
    if (login_picker_.providers[i] == runtime_.model.provider) {
      login_picker_.selected = i;
      break;
    }
  }
  login_picker_.entering_key = false;
  login_picker_.key.clear();
  login_picker_.active = !login_picker_.providers.empty();
}

void App::move_login(int delta) {
  if (login_picker_.providers.empty()) {
    return;
  }
  const auto size = static_cast<long long>(login_picker_.providers.size());
  auto index = static_cast<long long>(login_picker_.selected) + delta;
  if (index < 0) {
    index = size - 1;
  } else if (index >= size) {
    index = 0;
  }
  login_picker_.selected = static_cast<std::size_t>(index);
}

void App::begin_login_key() {
  if (login_picker_.providers.empty()) {
    return;
  }
  login_picker_.provider = login_picker_.providers[login_picker_.selected];
  if (login_picker_.provider == "github-copilot" || login_picker_.provider == "copilot") {
    emit_line(paint("\u00b7 github-copilot 需要设备码登录，请运行: pith auth login github-copilot",
                    c_dim()));
    ensure_blank_line();
    login_picker_.active = false;
    draw_footer();
    return;
  }
  login_picker_.entering_key = true;
  login_picker_.key.clear();
}

void App::save_login_key() {
  if (login_picker_.provider.empty() || login_picker_.key.empty()) {
    emit_line(paint("\u2717 API key 为空", c_error()));
    ensure_blank_line();
    draw_footer();
    return;
  }
  const auto saved = auth::save_auth_api_key(runtime_.agent_dir, login_picker_.provider,
                                             login_picker_.key);
  if (!saved) {
    emit_line(paint("\u2717 保存失败: " + saved.error().message, c_error()));
  } else {
    emit_line(paint("\u2713 已保存 " + login_picker_.provider +
                        " API key；执行 /reload 或重启后生效",
                    c_success()));
  }
  login_picker_.key.clear();
  login_picker_.entering_key = false;
  login_picker_.active = false;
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

void App::move_tree_picker(int delta) {
  if (tree_picker_.items.empty()) {
    return;
  }
  const auto size = static_cast<long long>(tree_picker_.items.size());
  auto index = static_cast<long long>(tree_picker_.selected) + delta;
  if (index < 0) {
    index = size - 1;
  } else if (index >= size) {
    index = 0;
  }
  tree_picker_.selected = static_cast<std::size_t>(index);
}

void App::apply_tree_picker(bool summarize) {
  if (!tree_picker_.active || tree_picker_.items.empty()) {
    return;
  }
  const std::string target = tree_picker_.items[tree_picker_.selected].id;
  tree_picker_.active = false;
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
