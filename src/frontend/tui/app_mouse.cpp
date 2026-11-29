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

void App::copy_last_message() {
  const std::string text = session::last_assistant_text(session_);
  if (text.empty()) {
    emit_line(paint("\u2717 没有可复制的 assistant 文本", c_error()));
    ensure_blank_line();
    draw_footer();
    return;
  }

  auto copied = copy_to_clipboard(text);
  if (copied) {
    emit_line(paint("\u2713 已复制 " + std::to_string(text.size()) + " 字符", c_success()));
  } else {
    // OSC 52 兜底；部分终端/tmux 需要显式开启。
    {
      std::lock_guard lock(io_);
      std::cout << "\x1b]52;c;" << base::base64_encode(text) << '\a' << std::flush;
    }
    emit_line(paint("\u00b7 剪贴板命令不可用，已尝试 OSC 52（" + copied.error().message + "）",
                    c_warning()));
  }
  ensure_blank_line();
  draw_footer();
}

void App::paste_clipboard() {
  if (auto image = read_clipboard_image()) {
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

  auto text_result = read_clipboard_text();
  if (text_result) {
    {
      std::lock_guard lock(io_);
      editor_.insert_paste(*text_result);
      refresh_completion();
    }
    if (running_ && steerable_.load(std::memory_order_relaxed)) {
      steering_active_.store(true, std::memory_order_relaxed);
    }
    draw_footer();
    return;
  }

  emit_line(paint("\u00b7 剪贴板不可用: " + text_result.error().message, c_dim()));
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
    const auto image = base::read_image_file(path);
    if (!image) {
      emit_line(paint("\u2717 " + image.error().message, c_error()));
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

  auto text = edit_externally(editor_.expanded_text());

  auto enabled = terminal_.enable();
  if (!enabled) {
    std::fprintf(stderr, "pith: %s\n", enabled.error().message.c_str());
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
    emit_line(paint("\u2717 " + text.error().message, c_error()));
    ensure_blank_line();
  } else {
    editor_.set_text(*text, text->size());
  }
  refresh_completion();
  draw_footer();
}

void App::apply_tool_expansion(bool expanded) {
  std::lock_guard lock(io_);
  std::size_t delta = 0;
  bool changed = false;
  for (std::size_t index = 0; index < tool_view_.blocks().size(); ++index) {
    auto& block = tool_view_.blocks()[index];
    if (!block.valid || block.line_count == 0) {
      continue;
    }
    const std::size_t start = block.start_line + delta;
    if (start > transcript_.lines().size()) {
      continue;
    }
    const std::size_t end = std::min(start + block.line_count, transcript_.lines().size());
    std::vector<std::string> replacement = tool_block_lines(index, expanded);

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
  tool_view_.expanded() = expanded;
  if (!tool_view_.blocks().empty() && tool_view_.blocks().back().text == tool_view_.last().text) {
    tool_view_.last() = tool_view_.blocks().back();
  }

  {
    std::lock_guard lock(io_);
    if (transcript_.lines().size() > kMaxTranscriptLines) {
      const std::size_t erased = transcript_.lines().size() - kMaxTranscriptLines;
      transcript_.lines().erase(transcript_.lines().begin(),
                              transcript_.lines().begin() + static_cast<std::ptrdiff_t>(erased));
      for (auto& block : tool_view_.blocks()) {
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
  if (index >= tool_view_.blocks().size()) {
    return {};
  }
  return render_tool_block(tool_view_.blocks()[index], expanded,
                           [this](std::string_view text, ToolLineStyle style) {
                             const char* code = c_dim();
                             if (style == ToolLineStyle::Add) {
                               code = c_success();
                             } else if (style == ToolLineStyle::Del) {
                               code = c_error();
                             } else if (style == ToolLineStyle::Hunk) {
                               code = c_accent();
                             } else if (style == ToolLineStyle::Error) {
                               code = c_error();
                             }
                             return paint(text, code);
                           });
}


bool App::toggle_tool_block_at(std::size_t line) {
  std::lock_guard lock(io_);
  const std::size_t index = find_tool_block_at(tool_view_.blocks(), line);
  if (index == static_cast<std::size_t>(-1)) {
    return false;
  }
  LastToolOutput& block = tool_view_.blocks()[index];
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
    for (std::size_t i = index + 1; i < tool_view_.blocks().size(); ++i) {
      tool_view_.blocks()[i].start_line = shift(tool_view_.blocks()[i].start_line);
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
      for (auto& other : tool_view_.blocks()) {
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
    if (tool_view_.blocks().back().text == tool_view_.last().text) {
      tool_view_.last() = tool_view_.blocks().back();
    }
    render_fullscreen();
    return true;
}

void App::toggle_tool_output() {
  std::lock_guard lock(io_);
  if (!tool_view_.last().valid && tool_view_.blocks().empty()) {
    emit_line(paint("\u00b7 没有可展开的工具输出", c_dim()));
    ensure_blank_line();
    return;
  }

  const char* color = tool_view_.last().is_error ? c_error() : c_dim();
  if (!fullscreen_) {
    const bool expand = !tool_view_.expanded();
    tool_view_.expanded() = expand;
    tool_view_.last().expanded = expand;
    if (expand) {
      if (!tool_view_.last().valid) {
        emit_line(paint("\u00b7 没有可展开的工具输出；后续输出将保持展开", c_dim()));
        ensure_blank_line();
        return;
      }
      emit_line(paint("\u00b7\u00b7\u00b7 full output \u00b7\u00b7\u00b7", c_dim()));
      emit_indented(tool_view_.last().text, color);
      ensure_newline();
      ensure_blank_line();
      emit_line(paint("\u00b7 后续工具输出将展开；regular 历史无法回改", c_dim()));
    } else {
      emit_line(paint("\u00b7 后续工具输出已折叠；regular 历史无法回改", c_dim()));
    }
    ensure_blank_line();
    return;
  }

  if (!tool_view_.blocks().empty()) {
    apply_tool_expansion(!tool_view_.expanded());
    return;
  }

  std::vector<std::string> block;
  if (tool_view_.last().expanded) {
    block = tool_view_.last().collapsed_lines;
  } else {
    auto raw = format_indented_lines(tool_view_.last().text);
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
    std::size_t start = std::min(tool_view_.last().start_line, transcript_.lines().size());
    const std::size_t end =
        std::min(start + tool_view_.last().line_count, transcript_.lines().size());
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
    tool_view_.last().start_line = start > erased ? start - erased : 0;
    tool_view_.last().line_count = block.size();
    tool_view_.last().expanded = !tool_view_.last().expanded;
  }
  render_fullscreen();
}

std::string App::selected_text() const {
  std::lock_guard lock(io_);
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
  std::lock_guard lock(io_);
  const std::string text = selected_text();
  selection_ = Selection{};
  if (text.empty()) {
    render_fullscreen();
    return;
  }
  auto copied = copy_to_clipboard(text);
  if (copied) {
    emit_line(paint("\u2713 已复制 " + std::to_string(text.size()) + " 字符", c_success()));
  } else {
    {
      std::lock_guard lock(io_);
      std::cout << "\x1b]52;c;" << base::base64_encode(text) << '\a' << std::flush;
    }
    emit_line(paint("\u00b7 剪贴板命令不可用，已尝试 OSC 52（" + copied.error().message + "）",
                    c_warning()));
  }
  ensure_blank_line();
  render_fullscreen();
}

void App::handle_mouse(const MouseEvent& event) {
  std::lock_guard lock(io_);
  if (!fullscreen_) {
    return;
  }
  // 去掉 shift/meta/ctrl 修饰位。
  const int button = event.button & ~(4 | 8 | 16);

  if (button == 64 || button == 65) {
    // 64 = 滚轮上，65 = 滚轮下。
    const bool wheel_up = button == 64;
    const bool picker_open = !pickers_.completion.items.empty() || pickers_.model.active ||
                             pickers_.session.active || pickers_.tree.active;
    if (!picker_open) {
      // 内容区：滚轮上查看更早内容（增大 offset）。
      scroll_fullscreen(wheel_up ? 3 : -3);
      render_fullscreen();
      return;
    }
    const int delta = wheel_up ? -1 : 1;
    if (pickers_.tree.active) {
      move_tree_picker(delta);
    } else if (pickers_.session.active) {
      move_session_picker(delta);
    } else if (pickers_.model.active) {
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
      if (hit.index < pickers_.completion.items.size()) {
        pickers_.completion.selected = hit.index;
      }
      break;
    case FooterHit::Kind::Model:
      if (hit.index < pickers_.model.items.size()) {
        pickers_.model.selected = hit.index;
      }
      break;
    case FooterHit::Kind::Session:
      if (hit.index < pickers_.session.items.size()) {
        pickers_.session.selected = hit.index;
      }
      break;
    case FooterHit::Kind::Tree:
      if (hit.index < pickers_.tree.items.size()) {
        pickers_.tree.selected = hit.index;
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
    if (hit.index < pickers_.completion.items.size()) {
      pickers_.completion.selected = hit.index;
      apply_selected_completion();
      refresh_completion();
    }
    break;
  case FooterHit::Kind::Model:
    if (hit.index < pickers_.model.items.size()) {
      pickers_.model.selected = hit.index;
      apply_model_picker();
    }
    break;
  case FooterHit::Kind::Session:
    if (hit.index < pickers_.session.items.size()) {
      pickers_.session.selected = hit.index;
      apply_session_picker();
    }
    break;
  case FooterHit::Kind::Tree:
    if (hit.index < pickers_.tree.items.size()) {
      pickers_.tree.selected = hit.index;
      apply_tree_picker(false);
    }
    break;
  case FooterHit::Kind::None:
    break;
  }
  draw_footer();
}

void App::open_search(std::string initial) {
  std::lock_guard lock(io_);
  if (!fullscreen_) {
    emit_line(
        paint("transcript 搜索仅支持 fullscreen 模式（regular 请用终端回滚搜索）", c_warning()));
    ensure_blank_line();
    draw_footer();
    return;
  }
  pickers_.completion = CompletionState{};
  pickers_.model.active = false;
  pickers_.session.active = false;
  pickers_.tree.active = false;
  search_.active = true;
  search_.query = std::move(initial);
  search_.selected = 0;
  update_search();
  jump_to_search();
  render_fullscreen();
}

void App::close_search() {
  std::lock_guard lock(io_);
  search_ = SearchState{};
  render_fullscreen();
}

void App::update_search() {
  std::lock_guard lock(io_);
  search_.matches = search_transcript(transcript_.lines(), search_.query);
  if (search_.matches.empty()) {
    search_.selected = 0;
  } else if (search_.selected >= search_.matches.size()) {
    search_.selected = search_.matches.size() - 1;
  }
}

void App::jump_to_search() {
  std::lock_guard lock(io_);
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
  std::lock_guard lock(io_);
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
  std::lock_guard lock(io_);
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
    permission_answer_.reset();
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
  while (!permission_answer_.has_value()) {
    if (abort != nullptr && abort->load(std::memory_order_relaxed)) {
      break;
    }
    permission_cv_.wait_for(wait_lock, std::chrono::milliseconds(50));
  }
  const bool allowed = permission_answer_.value_or(false);
  permission_answer_.reset();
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

} // namespace pi::tui
