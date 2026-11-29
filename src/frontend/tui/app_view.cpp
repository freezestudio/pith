#include "frontend/tui/app.hpp"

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
#include <chrono>
#include <cstdio>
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

void App::erase_footer_locked() {
  if (fullscreen_) {
    return;
  }
  if (working_line_) {
    std::cout << "\r\x1b[2K";
    working_line_ = false;
    at_line_start_ = true;
  }
  if (!footer_drawn_) {
    return;
  }
  // 光标停在输入区第 footer_cursor_row_ 行。footer 顶部在光标上方
  // (footer_cursor_row_ + 1) 行；resize 后旧分隔线可能被折成多行，
  // 按旧宽度/新宽度补上额外折行，避免残影。
  const std::size_t width = terminal_width();
  std::size_t lines = footer_cursor_row_ + 1;
  if (width > 0 && footer_rule_width_ > 0) {
    const std::size_t rule_lines = std::max<std::size_t>(1, (footer_rule_width_ + width - 1) / width);
    lines += rule_lines - 1;
  }
  std::cout << "\x1b[" << lines << "A\r\x1b[J";
  footer_drawn_ = false;
  footer_cursor_row_ = 0;
  footer_rule_width_ = 0;
  at_line_start_ = true;
}

std::vector<std::string> App::footer_lines(std::size_t width, std::size_t& cursor_column,
                                           std::size_t& cursor_row,
                                           std::vector<FooterHit>* hits) {
  StackComponent root;
  cursor_row = 0;
  const auto push = [&](std::string line, FooterHit hit = {}) {
    root.add(std::make_unique<TextComponent>(std::move(line)));
    if (hits != nullptr) {
      hits->push_back(hit);
    }
  };
  std::string rule;
  rule.reserve(width * 3);
  for (std::size_t i = 0; i < width; ++i) {
    rule += "\u2500";
  }
  push(paint(rule, c_dim()));

  if (search_.active) {
    const std::string count = search_.matches.empty() ? "0/0"
                                                      : std::to_string(search_.selected + 1) + "/" +
                                                            std::to_string(search_.matches.size());
    const std::string query_line = " Find: " + search_.query + "  (" + count + ")";
    push(paint(clip_display(query_line, width), c_accent()));
    cursor_column = std::min(width, pi::utf8::display_width(" Find: " + search_.query));
    if (!search_.query.empty() && search_.matches.empty()) {
      push(paint("  (no matches)", c_dim()));
    }
    const std::size_t visible = std::min<std::size_t>(search_.matches.size(), 6);
    const std::size_t first = search_.selected >= visible ? search_.selected - visible + 1 : 0;
    for (std::size_t i = first; i < first + visible && i < search_.matches.size(); ++i) {
      const auto& match = search_.matches[i];
      const bool selected = i == search_.selected;
      std::string line = std::string{" "} + (selected ? "\u2192 " : "  ") + " " +
                         std::to_string(match.line + 1) + ": " + match.preview;
      push(paint(clip_display(line, width), selected ? c_accent() : c_dim()));
    }
    push(paint(rule, c_dim()));
  } else {
    const std::string& text = editor_.text();
    const std::size_t cursor = editor_.cursor();
    const bool steering = running_ && steerable_.load(std::memory_order_relaxed);
    const std::string prefix = steering ? std::string{"\u21b3"} : std::string{" "};
    const std::size_t prefix_width = pi::utf8::display_width(prefix);
    const std::size_t available = width > prefix_width ? width - prefix_width : 1;

    // 拆逻辑行并定位光标所在行；'\n' 位置归到当前行末尾。
    struct Row {
      std::size_t start = 0;
      std::size_t end = 0;
    };
    std::vector<Row> rows;
    std::size_t row_start = 0;
    std::size_t cursor_line = 0;
    bool cursor_found = false;
    while (true) {
      const std::size_t newline = text.find('\n', row_start);
      const std::size_t row_end = newline == std::string::npos ? text.size() : newline;
      if (!cursor_found && cursor >= row_start && cursor <= row_end) {
        cursor_line = rows.size();
        cursor_found = true;
      }
      rows.push_back(Row{row_start, row_end});
      if (newline == std::string::npos) {
        break;
      }
      row_start = newline + 1;
    }

    // 最多显示 8 行，保证光标行在窗口内。
    constexpr std::size_t kMaxVisibleInputRows = 8;
    std::size_t first = 0;
    if (rows.size() > kMaxVisibleInputRows) {
      first = cursor_line >= kMaxVisibleInputRows ? cursor_line - (kMaxVisibleInputRows - 1) : 0;
      if (first + kMaxVisibleInputRows > rows.size()) {
        first = rows.size() - kMaxVisibleInputRows;
      }
    }
    cursor_row = cursor_line - first;

    const std::size_t last = std::min(rows.size(), first + kMaxVisibleInputRows);
    for (std::size_t row = first; row < last; ++row) {
      const std::size_t row_begin = rows[row].start;
      const std::size_t row_end = rows[row].end;
      std::size_t start = row_begin;
      if (row == cursor_line) {
        // 水平滚动：保证光标列在可视宽度内。
        while (start < cursor && pi::utf8::display_width(std::string_view{text}.substr(
                                     start, cursor - start)) >= available) {
          start = pi::utf8::next_codepoint(text, start);
        }
      }
      std::size_t end = start;
      std::size_t used = 0;
      while (end < row_end) {
        const auto decoded = pi::utf8::decode(text, end);
        const std::size_t cell =
            static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
        if (used + cell > available) {
          break;
        }
        used += cell;
        end += decoded.length;
      }
      push(prefix + std::string{text.substr(start, end - start)});
      if (row == cursor_line) {
        cursor_column = prefix_width + pi::utf8::display_width(
                                             std::string_view{text}.substr(start, cursor - start));
      }
    }
    push(paint(rule, c_dim()));
  }

  if (!pickers_.completion.items.empty()) {
    const std::size_t visible = std::min<std::size_t>(pickers_.completion.items.size(), 6);
    pickers_.completion.selected = std::min(pickers_.completion.selected, pickers_.completion.items.size() - 1);
    const std::size_t first =
        pickers_.completion.selected >= visible ? pickers_.completion.selected - visible + 1 : 0;
    const std::size_t last = std::min(pickers_.completion.items.size(), first + visible);
    for (std::size_t i = first; i < last; ++i) {
      const bool selected = i == pickers_.completion.selected;
      const auto& item = pickers_.completion.items[i];
      std::string line = std::string{" "} + (selected ? "\u2192 " : "  ") + item.label;
      if (!item.description.empty()) {
        line += "  " + item.description;
      }
      push(paint(clip_display(line, width), selected ? c_accent() : c_dim()),
           FooterHit{FooterHit::Kind::Completion, i});
    }
    push(paint("  (" + std::to_string(pickers_.completion.selected + 1) + "/" +
                   std::to_string(pickers_.completion.items.size()) + ")",
               c_dim()));
  }

  if (pickers_.model.active) {
    push(paint(clip_display(" Filter: " + pickers_.model.query, width), c_dim()));
    if (pickers_.model.items.empty()) {
      push(paint("  (no matches)", c_dim()));
    } else {
      const std::size_t visible = std::min<std::size_t>(pickers_.model.items.size(), 8);
      pickers_.model.selected = std::min(pickers_.model.selected, pickers_.model.items.size() - 1);
      const std::size_t first =
          pickers_.model.selected >= visible ? pickers_.model.selected - visible + 1 : 0;
      const std::size_t last = std::min(pickers_.model.items.size(), first + visible);
      for (std::size_t i = first; i < last; ++i) {
        const auto* item = pickers_.model.items[i];
        const bool selected = i == pickers_.model.selected;
        const bool current =
            item->provider == runtime_.model.provider && item->id == runtime_.model.id;
        std::string line = std::string{" "} + (selected ? "\u2192 " : "  ") +
                           (current ? "* " : "  ") + item->provider + "/" + item->id + "  " +
                           provider::format_token_count(item->context_window);
        push(paint(clip_display(line, width),
                   selected ? c_accent() : (current ? c_success() : c_dim())),
             FooterHit{FooterHit::Kind::Model, i});
      }
      push(paint("  (" + std::to_string(pickers_.model.selected + 1) + "/" +
                     std::to_string(pickers_.model.items.size()) + ")",
                 c_dim()));
    }
  }

  if (pickers_.session.active) {
    if (pickers_.session.renaming) {
      push(paint(clip_display(" Rename: " + pickers_.session.rename_buffer, width), c_accent()));
      push(paint(clip_display(" Enter 保存  \u00b7  Esc 取消", width), c_dim()));
    } else {
      push(paint(clip_display(
                     " Ctrl-R 重命名  \u00b7  Ctrl-D 删除  \u00b7  Ctrl-S 排序  \u00b7  Ctrl-P 路径  \u00b7  Esc 取消",
                     width),
                 c_dim()));
      push(paint(clip_display(" Filter: " + pickers_.session.query, width), c_dim()));
    }
    if (pickers_.session.items.empty()) {
      push(paint("  (no matches)", c_dim()));
    } else {
      const std::size_t visible = std::min<std::size_t>(pickers_.session.items.size(), 8);
      pickers_.session.selected =
          std::min(pickers_.session.selected, pickers_.session.items.size() - 1);
      const std::size_t first =
          pickers_.session.selected >= visible ? pickers_.session.selected - visible + 1 : 0;
      const std::size_t last = std::min(pickers_.session.items.size(), first + visible);
      for (std::size_t i = first; i < last; ++i) {
        const auto& item = pickers_.session.items[i];
        const bool selected = i == pickers_.session.selected;
        const bool current = item.path == runtime_.session_path;
        const std::string label =
            pickers_.session.show_path
                ? item.path.native()
                : (item.name.empty() ? item.path.filename().native() : item.name);
        std::string line =
            std::string{" "} + (selected ? "\u2192 " : "  ") + (current ? "* " : "  ") + label;
        push(paint(clip_display(line, width),
                   selected ? c_accent() : (current ? c_success() : c_dim())),
             FooterHit{FooterHit::Kind::Session, i});
      }
      push(paint("  (" + std::to_string(pickers_.session.selected + 1) + "/" +
                     std::to_string(pickers_.session.items.size()) + ")",
                 c_dim()));
    }
  }

  if (pickers_.tree.active) {
    push(paint(clip_display(
                   " Enter 切换并总结  \u00b7  Tab 直接切换  \u00b7  Ctrl-\u2190/\u2192 折叠/展开  \u00b7  Ctrl-D/T/U/L/A 过滤  \u00b7  Alt-L 标签  \u00b7  Alt-T 时间戳  \u00b7  Esc 取消",
                   width),
               c_dim()));
    if (pickers_.tree.labeling) {
      push(paint(clip_display(" Label: " + pickers_.tree.label_buffer, width), c_accent()));
    }
    push(paint(clip_display(" Filter: " + pickers_.tree.query, width), c_dim()));
    if (pickers_.tree.items.empty()) {
      push(paint("  (no matches)", c_dim()));
    } else {
      const std::size_t visible = std::min<std::size_t>(pickers_.tree.items.size(), 8);
      pickers_.tree.selected = std::min(pickers_.tree.selected, pickers_.tree.items.size() - 1);
      const std::size_t first =
          pickers_.tree.selected >= visible ? pickers_.tree.selected - visible + 1 : 0;
      const std::size_t last = std::min(pickers_.tree.items.size(), first + visible);
      std::string current_leaf;
      if (const auto leaf = session_.active_leaf()) {
        current_leaf = std::string{*leaf};
      }
      for (std::size_t i = first; i < last; ++i) {
        const auto& item = pickers_.tree.items[i];
        const bool selected = i == pickers_.tree.selected;
        const bool current = item.id == current_leaf;
        std::string label_prefix;
        if (const auto found = pickers_.tree.labels.find(item.id);
            found != pickers_.tree.labels.end()) {
          label_prefix = "[" + found->second;
          if (pickers_.tree.show_label_time) {
            if (const auto stamp = pickers_.tree.label_timestamps.find(item.id);
                stamp != pickers_.tree.label_timestamps.end() && !stamp->second.empty()) {
              label_prefix += " @" + stamp->second;
            }
          }
          label_prefix += "] ";
        }
        std::string line = std::string{" "} + (selected ? "\u2192 " : "  ") +
                           std::string(std::min<std::size_t>(item.depth, 16) * 2, ' ') +
                           (item.has_children
                                ? (pickers_.tree.collapsed.contains(item.id) ? "\u25b8 " : "\u25be ")
                                : "  ") +
                           (current ? "* " : "") + item.id + "  " + label_prefix + item.preview;
        push(paint(clip_display(line, width),
                   selected ? c_accent() : (current ? c_success() : c_dim())),
             FooterHit{FooterHit::Kind::Tree, i});
      }
      push(paint("  (" + std::to_string(pickers_.tree.selected + 1) + "/" +
                     std::to_string(pickers_.tree.items.size()) + ")  filter=" +
                     (pickers_.tree.filter == TreePicker::Filter::NoTools
                          ? "no-tools"
                          : pickers_.tree.filter == TreePicker::Filter::UserOnly
                                ? "user"
                                : pickers_.tree.filter == TreePicker::Filter::LabeledOnly ? "labeled"
                                                                                        : "all"),
                 c_dim()));
    }
  }

  if (pickers_.login.active) {
    if (pickers_.login.entering_key) {
      push(paint(clip_display(" API key for " + pickers_.login.provider + ": " +
                                  std::string(pickers_.login.key.size(), '*'),
                              width),
                 c_accent()));
      push(paint(clip_display(" Enter 保存  \u00b7  Esc 取消", width), c_dim()));
    } else {
      push(paint(clip_display(" \u2191/\u2193 选择 provider  \u00b7  Enter 输入 API key  \u00b7  Esc 取消",
                              width),
                 c_dim()));
      const std::size_t visible = std::min<std::size_t>(pickers_.login.providers.size(), 10);
      pickers_.login.selected =
          std::min(pickers_.login.selected, pickers_.login.providers.size() - 1);
      const std::size_t first =
          pickers_.login.selected >= visible ? pickers_.login.selected - visible + 1 : 0;
      const std::size_t last =
          std::min(pickers_.login.providers.size(), first + visible);
      for (std::size_t i = first; i < last; ++i) {
        const bool selected = i == pickers_.login.selected;
        if (selected) {
          push(paint(clip_display(" \u2192 " + pickers_.login.providers[i], width), c_accent()));
        } else {
          push(paint(clip_display("   " + pickers_.login.providers[i], width), c_dim()));
        }
      }
      push(paint("  (" + std::to_string(pickers_.login.selected + 1) + "/" +
                     std::to_string(pickers_.login.providers.size()) + ")",
                 c_dim()));
    }
  }

  if (pickers_.settings.active) {
    push(paint(clip_display(" \u2191/\u2193 选择  \u00b7  \u2190/\u2192 修改  \u00b7  Esc 关闭", width),
               c_dim()));
    for (std::size_t i = 0; i < pickers_.settings.items.size(); ++i) {
      const auto& item = pickers_.settings.items[i];
      const bool selected = i == pickers_.settings.selected;
      const std::string value = item.values.empty()
                                    ? std::string{}
                                    : item.values[std::min(item.index, item.values.size() - 1)];
      std::string line =
          std::string{" "} + (selected ? "\u2192 " : "  ") + item.label + ": " + value;
      push(paint(clip_display(line, width), selected ? c_accent() : c_dim()),
           FooterHit{FooterHit::Kind::None, i});
    }
    push(paint("  (" + std::to_string(pickers_.settings.selected + 1) + "/" +
                   std::to_string(pickers_.settings.items.size()) + ")",
               c_dim()));
  }

  if (pickers_.scoped_models.active) {
    push(paint(clip_display(
                   " Space/Enter 切换  \u00b7  Ctrl-A 全选  \u00b7  Ctrl-X 全不选  \u00b7  Ctrl-S 保存  \u00b7  Esc 取消",
                   width),
               c_dim()));
    const std::size_t visible = std::min<std::size_t>(pickers_.scoped_models.items.size(), 10);
    pickers_.scoped_models.selected = std::min(
        pickers_.scoped_models.selected, pickers_.scoped_models.items.size() - 1);
    const std::size_t first = pickers_.scoped_models.selected >= visible
                                  ? pickers_.scoped_models.selected - visible + 1
                                  : 0;
    const std::size_t last =
        std::min(pickers_.scoped_models.items.size(), first + visible);
    for (std::size_t i = first; i < last; ++i) {
      const auto& item = pickers_.scoped_models.items[i];
      const bool selected = i == pickers_.scoped_models.selected;
      const bool current = item.info->provider == runtime_.model.provider &&
                           item.info->id == runtime_.model.id;
      std::string line = std::string{" "} + (selected ? "\u2192 " : "  ") +
                         (item.enabled ? "[x] " : "[ ] ") +
                         (current ? "* " : "  ") + item.info->provider + "/" + item.info->id;
      push(paint(clip_display(line, width),
                 selected ? c_accent() : (current ? c_success() : c_dim())));
    }
    std::size_t enabled = 0;
    for (const auto& item : pickers_.scoped_models.items) {
      if (item.enabled) {
        ++enabled;
      }
    }
    push(paint("  (" + std::to_string(enabled) + "/" +
                   std::to_string(pickers_.scoped_models.items.size()) + " enabled)",
               c_dim()));
  }

  if (trust_prompt_active_) {
    push(paint(clip_display(" \u26a0 项目本地资源未信任 [y/N]", width), c_warning()));
  }

  if (permission_pending_.load(std::memory_order_relaxed)) {
    std::string detail = permission_tool_;
    if (permission_args_.is_object()) {
      const std::string command = permission_args_.value("command", "");
      const std::string path = permission_args_.value("path", "");
      if (!command.empty()) {
        detail += ": " + one_line(command);
      } else if (!path.empty()) {
        detail += ": " + path;
      }
    }
    detail = clip_display(" \u26a0 " + detail + "  [" + permission_reason_ + "]  y/N", width);
    push(paint(detail, c_warning()));
  }

  if (plugin_ui_.active) {
    push(paint(clip_display(" \u26a0 " + plugin_ui_.title, width), c_warning()));
    if (plugin_ui_.select) {
      if (!plugin_ui_.query.empty()) {
        push(paint(clip_display("   /" + plugin_ui_.query, width), c_dim()));
      }
      if (plugin_ui_.selected < plugin_ui_.visible.size()) {
        const auto& item = plugin_ui_.visible[plugin_ui_.selected];
        const bool checked = plugin_ui_.checked.contains(item.value);
        push(paint(clip_display("   " + std::string{checked ? "[x] " : ""} + item.label +
                                    (plugin_ui_.multiple ? "  [Space Enter Esc]"
                                                         : "  [\u2191/\u2193 Enter Esc]"),
                                width),
                    c_accent()));
      }
    } else {
      push(paint(clip_display("   " + plugin_ui_.input + "  [Enter Esc]", width), c_accent()));
    }
  }

  std::string cwd_line = cwd_.native();
  // 运行中 worker 可能 append entry，session_name() 不是线程安全的快照。
  const std::string session_name = running_ ? std::string{} : session_.session_name();
  if (!session_name.empty()) {
    cwd_line += "  \u00b7  " + session_name;
  }
  if (tui_stats_ && frame_count_ > 0) {
    char stats[64];
    std::snprintf(stats, sizeof(stats), "  \u00b7  frame %.1fms", frame_last_ms_);
    cwd_line += stats;
  }
  push(paint(clip_display(cwd_line, width), c_dim()));
  std::string status = status_line();
  if (working_) {
    status += "  \u280b Working";
  }
  push(std::move(status));

  std::vector<std::string> lines;
  root.render(width, lines);
  return lines;
}

void App::draw_footer() {
  if (fullscreen_) {
    render_fullscreen();
    return;
  }

  std::lock_guard lock(io_);
  erase_footer_locked();
  if (!at_line_start_) {
    std::cout << '\n';
    at_line_start_ = true;
  }

  const std::size_t width = usable_width();
  std::size_t cursor_column = 0;
  std::size_t cursor_row = 0;
  const auto lines = footer_lines(width, cursor_column, cursor_row);
  for (std::size_t i = 0; i < lines.size(); ++i) {
    std::cout << "\r\x1b[2K" << lines[i];
    if (i + 1 < lines.size()) {
      std::cout << '\n';
    }
  }
  const std::size_t tail = 2 + cursor_row;
  const std::size_t up = lines.size() > tail ? lines.size() - tail : 0;
  if (up > 0) {
    std::cout << "\x1b[" << up << "A";
  }
  std::cout << '\r';
  if (cursor_column > 0) {
    std::cout << "\x1b[" << cursor_column << "C";
  }
  std::cout.flush();
  footer_drawn_ = true;
  footer_cursor_row_ = cursor_row;
  footer_rule_width_ = width;
  at_line_start_ = false;
}

void App::append_fullscreen(std::string_view text) {
  std::lock_guard lock(io_);
  transcript_.append(text, kMaxTranscriptLines, tool_stream_start_line_);
  at_line_start_ = transcript_.pending().empty();
}

void App::scroll_fullscreen(int lines) {
  if (!fullscreen_) {
    return;
  }
  std::lock_guard lock(io_);
  transcript_.scroll(lines);
}

void App::adjust_prompt_lines(std::size_t erased) {
  std::lock_guard lock(io_);
  transcript_.adjust_prompt_lines(erased);
}

void App::jump_prompt(int direction) {
  std::lock_guard lock(io_);
  if (!fullscreen_ || transcript_.prompt_lines().empty()) {
    emit_line(paint("\u00b7 没有用户消息可跳转", c_dim()));
    ensure_blank_line();
    return;
  }
  const std::size_t top = transcript_.viewport_start();
  std::size_t target = top;
  if (direction < 0) {
    for (const std::size_t line : transcript_.prompt_lines()) {
      if (line < top) {
        target = line;
      } else {
        break;
      }
    }
    if (target == top) {
      target = transcript_.prompt_lines().front();
    }
  } else {
    bool found = false;
    for (const std::size_t line : transcript_.prompt_lines()) {
      if (line > top) {
        target = line;
        found = true;
        break;
      }
    }
    if (!found) {
      target = transcript_.prompt_lines().back();
    }
  }
  const std::size_t viewport = transcript_.viewport_height() > 0
                                   ? transcript_.viewport_height()
                                   : terminal_height();
  transcript_.scroll_to_line(target, viewport);
  render_fullscreen();
}

void App::render_fullscreen() {
  const auto frame_start = std::chrono::steady_clock::now();
  std::lock_guard lock(io_);
  const std::size_t width = usable_width();
  const std::size_t height = terminal_height();
  std::size_t cursor_column = 0;
  std::size_t cursor_row = 0;
  footer_hits_.clear();
  const auto footer = footer_lines(width, cursor_column, cursor_row, &footer_hits_);
  const std::size_t footer_height = footer.size();
  const std::size_t viewport = height > footer_height ? height - footer_height : 0;
  footer_top_row_ = viewport + 1;

  transcript_.set_viewport(viewport);
  const std::size_t start = transcript_.viewport_start();

  // 整帧先拼接到一个缓冲区再一次写出，避免逐行触发 stdout 刷新/系统调用。
  std::string frame;
  frame.reserve((width + 32) * (viewport + footer.size() + 4) * 2 + 256);
  auto put = [&frame](std::string_view text) { frame.append(text); };
  auto put_number = [&frame](std::size_t value) { frame += std::to_string(value); };

  put("\x1b[?25l");
  if (!transcript_.images().empty()) {
    put(kitty_delete_all_sequence());
    for (auto& image : transcript_.images()) {
      image.transmitted = false;
    }
  }
  for (std::size_t row = 0; row < viewport; ++row) {
    const std::size_t index = start + row;
    std::string_view line = transcript_.row_at(index);
    std::string rendered{line};
    if (selection_.active) {
      std::size_t start_line = selection_.start_line;
      std::size_t start_col = selection_.start_col;
      std::size_t end_line = selection_.end_line;
      std::size_t end_col = selection_.end_col;
      if (start_line > end_line || (start_line == end_line && start_col > end_col)) {
        std::swap(start_line, end_line);
        std::swap(start_col, end_col);
      }
      if (index >= start_line && index <= end_line) {
        const std::size_t begin = index == start_line ? start_col : 0;
        const std::size_t end = index == end_line ? end_col + 1 : 1'000'000;
        if (end > begin) {
          rendered =
              highlight_ansi_span(rendered, begin, end, "\x1b[7m", "\x1b[27m");
        }
      }
    }
    if (search_.active && !search_.matches.empty() && search_.selected < search_.matches.size() &&
        search_.matches[search_.selected].line == index) {
      const auto& match = search_.matches[search_.selected];
      rendered =
          highlight_ansi_span(rendered, match.start_col, match.end_col, "\x1b[7m", "\x1b[27m");
    }
    put("\x1b[");
    put_number(row + 1);
    put(";1H\x1b[2K");
    put(crop_ansi(rendered, width));
  }
  for (std::size_t i = 0; i < footer.size(); ++i) {
    put("\x1b[");
    put_number(viewport + 1 + i);
    put(";1H\x1b[2K");
    put(crop_ansi(footer[i], width));
  }
  const std::size_t total = transcript_.total_rows();
  const std::size_t max_offset = total > viewport ? total - viewport : 0;
  if (total > viewport && viewport > 1 && width > 4) {
    const std::size_t thumb_len =
        std::max<std::size_t>(1, viewport * viewport / std::max<std::size_t>(total, 1));
    const std::size_t thumb_start =
        max_offset > 0 ? start * (viewport - thumb_len) / max_offset : 0;
    put("\x1b[?7l");
    for (std::size_t row = 0; row < viewport; ++row) {
      const bool thumb = row >= thumb_start && row < thumb_start + thumb_len;
      put("\x1b[");
      put_number(row + 1);
      put(";");
      put_number(width);
      put("H");
      put(thumb ? paint("\u2588", c_accent()) : paint("\u2502", c_dim()));
    }
    put("\x1b[?7h");
  }
  if (!transcript_.images().empty() && viewport > 0) {
    const std::size_t image_width =
        std::min<std::size_t>(40, width > 2 ? width - 2 : 1);
    for (auto& image : transcript_.images()) {
      if (image.start_line >= start + viewport ||
          image.start_line + image.height <= start) {
        continue;
      }
      const std::size_t row =
          image.start_line >= start ? image.start_line - start + 1 : 1;
      const std::size_t image_height =
          std::min(std::max<std::size_t>(1, image.height), viewport - row + 1);
      if (!image.transmitted) {
        put(kitty_transmit_sequence(image.base64, image.id));
        image.transmitted = true;
      }
      put("\x1b[");
      put_number(row);
      put(";1H");
      put(kitty_place_sequence(image.id, image_width, image_height));
    }
  }
  const std::size_t input_row = viewport + 2 + cursor_row;
  put("\x1b[");
  put_number(input_row);
  put(";");
  put_number(cursor_column + 1);
  put("H\x1b[?25h");
  std::cout.write(frame.data(), static_cast<std::streamsize>(frame.size()));
  std::cout.flush();
  at_line_start_ = false;
  const double frame_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frame_start)
          .count();
  ++frame_count_;
  frame_last_ms_ = frame_ms;
  frame_total_ms_ += frame_ms;
  frame_max_ms_ = std::max(frame_max_ms_, frame_ms);
  if (frame_ms > 16.0) {
    ++frame_slow_;
  }
}

} // namespace pi::tui
