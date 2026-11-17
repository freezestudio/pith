#include "tui/app.hpp"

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

namespace {

const char* kReset = "\x1b[0m";
constexpr std::size_t kMaxTranscriptLines = 5000;

std::atomic_bool g_resize_pending{false};
std::atomic_bool g_terminate_requested{false};
int g_wake_fd = -1;

void wake_from_signal() {
  if (g_wake_fd >= 0) {
    const char byte = 1;
    const ssize_t ignored = ::write(g_wake_fd, &byte, 1);
    (void)ignored;
  }
}

void on_sigwinch(int) {
  g_resize_pending.store(true, std::memory_order_relaxed);
  wake_from_signal();
}

void on_terminate(int) {
  g_terminate_requested.store(true, std::memory_order_relaxed);
  wake_from_signal();
}

// 按码点裁剪，避免切断 UTF-8。
std::string clip(std::string_view text, std::size_t max_chars) {
  std::size_t count = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if ((static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) {
      continue;
    }
    if (count == max_chars) {
      return std::string{text.substr(0, i)} + "\u2026";
    }
    ++count;
  }
  return std::string{text};
}

std::string clip_display(std::string_view text, std::size_t max_width) {
  if (max_width == 0) {
    return {};
  }
  std::size_t width = 0;
  std::size_t offset = 0;
  while (offset < text.size()) {
    const auto decoded = pi::utf8::decode(text, offset);
    const std::size_t cell = static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    if (width + cell > max_width) {
      return std::string{text.substr(0, offset)} + "\u2026";
    }
    width += cell;
    offset += decoded.length;
  }
  return std::string{text};
}

std::string crop_ansi(std::string_view text, std::size_t max_width) {
  std::string out;
  std::size_t width = 0;
  std::size_t i = 0;
  while (i < text.size()) {
    if (text[i] == '\x1b' && i + 1 < text.size() && text[i + 1] == '[') {
      std::size_t j = i + 2;
      while (j < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[j]);
        if (c >= 0x40 && c <= 0x7E) {
          ++j;
          break;
        }
        ++j;
      }
      out.append(text.substr(i, j - i));
      i = j;
      continue;
    }
    const auto decoded = pi::utf8::decode(text, i);
    const std::size_t cell = static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    if (width + cell > max_width) {
      out += "\x1b[0m";
      break;
    }
    out.append(text.substr(i, decoded.length));
    width += cell;
    i += decoded.length;
  }
  return out;
}

std::string one_line(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    out.push_back(c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
  }
  return out;
}

// 按可见列截取文本（[start_col, end_col)）；跨列字符整体保留。
std::string slice_columns(std::string_view text, std::size_t start_col, std::size_t end_col) {
  std::string out;
  std::size_t offset = 0;
  std::size_t column = 0;
  while (offset < text.size()) {
    const auto decoded = pi::utf8::decode(text, offset);
    const std::size_t width =
        static_cast<std::size_t>(std::max(0, pi::utf8::codepoint_width(decoded.codepoint)));
    const std::size_t next = column + width;
    if (next > start_col && column < end_col) {
      out.append(text.substr(offset, decoded.length));
    }
    column = next;
    offset += decoded.length;
  }
  return out;
}

std::string shell_quote(std::string_view text) {
  std::string out{"'"};
  for (char c : text) {
    if (c == '\'') {
      out += "'\\''";
    } else {
      out.push_back(c);
    }
  }
  out.push_back('\'');
  return out;
}

std::string local_timestamp() {
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
  localtime_r(&now, &tm);
  char buffer[32] = {};
  std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &tm);
  return buffer;
}

std::string message_text(const agent::Json& message) {
  const auto content = message.find("content");
  if (content == message.end() || !content->is_array()) {
    return {};
  }
  std::string out;
  for (const auto& block : *content) {
    if (block.is_object() && block.value("type", "") == "text") {
      out += block.value("text", "");
    }
  }
  return out;
}

std::string trim_copy(std::string_view text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) {
    ++begin;
  }
  while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) {
    --end;
  }
  return std::string{text.substr(begin, end - begin)};
}

std::string lower_copy(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

bool is_thinking_level(std::string_view level) {
  return level == "off" || level == "minimal" || level == "low" || level == "medium" ||
         level == "high" || level == "xhigh" || level == "max";
}

std::string provider_effort(std::string_view level) {
  if (level == "minimal" || level == "low") {
    return "low";
  }
  if (level == "xhigh" || level == "max") {
    return "max";
  }
  return std::string{level};
}

} // namespace

App::App(agent::AgentLoop& loop, session::Session& session, runtime::Runtime& runtime,
         context::Resources resources, std::string model, std::filesystem::path cwd,
         std::string initial_prompt, bool open_resume_picker, bool show_startup,
         std::string session_note, bool fullscreen, std::vector<provider::Json> initial_images,
         Theme theme, Keybindings keybindings)
    : loop_(loop), session_(session), runtime_(runtime), resources_(std::move(resources)),
      model_(std::move(model)), cwd_(std::move(cwd)), initial_prompt_(std::move(initial_prompt)),
      pending_images_(std::move(initial_images)), theme_(std::move(theme)),
      keybindings_(std::move(keybindings)), open_resume_picker_(open_resume_picker),
      show_startup_(show_startup), session_note_(std::move(session_note)), fullscreen_(fullscreen) {
  color_ = std::getenv("NO_COLOR") == nullptr;
  hide_thinking_ = runtime_.settings.hide_thinking_block;
  show_images_ = runtime_.settings.show_images;
  trust_prompt_active_ = !runtime_.project_trusted && runtime_.project_has_local_resources &&
                         !runtime_.project_trust_explicit && !runtime_.project_trust_known;
  markdown_.set_color(color_);
  markdown_.set_theme(theme_);
  loop_.options().confirm_tool = [this](const std::string& tool, const provider::Json& args,
                                        const std::string& reason, const std::atomic_bool* abort) {
    return confirm_tool_call(tool, args, reason, abort);
  };
}

App::~App() {
  for (int* fd : {&wake_read_, &wake_write_}) {
    if (*fd >= 0) {
      ::close(*fd);
      *fd = -1;
    }
  }
}

std::string App::paint(std::string_view text, const char* code) const {
  if (!color_) {
    return std::string{text};
  }
  return std::string{code} + std::string{text} + kReset;
}

App::SessionRequest App::take_session_request() {
  SessionRequest request;
  request.action = session_action_;
  request.path = std::move(resume_path_);
  session_action_ = SessionAction::None;
  return request;
}

void App::wake_main() const {
  if (wake_write_ >= 0) {
    const char byte = 1;
    const ssize_t ignored = ::write(wake_write_, &byte, 1);
    (void)ignored;
  }
}

std::size_t App::usable_width() const {
  const std::size_t width = terminal_width();
  return width > 1 ? width - 1 : 1;
}

StatusInfo App::status_info() const {
  StatusInfo info;
  // assistant 消息 + compaction/branch_summary，均为线程安全快照。
  for (const auto& usage : session_.usage_snapshot()) {
    const std::int64_t input = usage.value("input", std::int64_t{0});
    const std::int64_t cache_read = usage.value("cacheRead", std::int64_t{0});
    const std::int64_t cache_write = usage.value("cacheWrite", std::int64_t{0});
    info.input_tokens += input;
    info.output_tokens += usage.value("output", std::int64_t{0});
    info.cache_read_tokens += cache_read;
    info.cache_write_tokens += cache_write;
    const std::int64_t prompt = input + cache_read + cache_write;
    if (prompt > 0) {
      info.cache_hit_percent =
          static_cast<double>(cache_read) * 100.0 / static_cast<double>(prompt);
    }
    const auto cost = usage.find("cost");
    if (cost != usage.end() && cost->is_object()) {
      info.cost += cost->value("total", 0.0);
    }
  }
  info.context_tokens = loop_.estimated_context_tokens();
  info.context_window = loop_.options().compaction.context_window;
  info.auto_compaction = loop_.options().compaction.enabled;
  info.queued_count = loop_.queued_count();
  info.provider = runtime_.model.provider;
  info.model = model_;
  info.thinking = loop_.options().thinking ? loop_.options().thinking_level : "off";
  info.sandbox = loop_.options().sandbox.workspace_only ? "workspace" : std::string{};
  return info;
}

std::string App::status_line() const {
  return format_status_line(status_info(), usable_width());
}

void App::enable_keyboard_protocol(bool enable) {
  if (enable) {
    // Kitty keyboard protocol：push flags 1（disambiguate escape codes）；
    // xterm modifyOtherKeys level 2 作为回退。终端不支持时会忽略。
    std::cout << "\x1b[>1u\x1b[>4;2m" << std::flush;
  } else {
    std::cout << "\x1b[<u\x1b[>4;0m" << std::flush;
  }
}

void App::print_resources() {
  const std::size_t content_width = usable_width() > 2 ? usable_width() - 2 : 1;
  const auto print_wrapped = [&](std::string_view label, const std::vector<std::string>& items) {
    if (items.empty()) {
      return;
    }
    emit_line(paint(label, c_accent()));
    std::string line = "  ";
    bool first = true;
    for (const auto& item : items) {
      const std::string piece = first ? item : ", " + item;
      if (line.size() > 2 && pi::utf8::display_width(line + piece) > content_width) {
        emit_line(paint(line, c_dim()));
        line = "  " + item;
      } else {
        line += piece;
      }
      first = false;
    }
    if (line != "  ") {
      emit_line(paint(line, c_dim()));
    }
  };

  if (!runtime_.context_files.empty()) {
    emit_line(paint("[Context]", c_accent()));
    for (const auto& path : runtime_.context_files) {
      emit_line(paint("  " + clip_display(path.native(), content_width), c_dim()));
    }
  }
  std::vector<std::string> skills;
  skills.reserve(resources_.skills.size());
  for (const auto& skill : resources_.skills) {
    skills.push_back(skill.name);
  }
  print_wrapped("[Skills]", skills);

  std::vector<std::string> prompts;
  prompts.reserve(resources_.templates.size() + resources_.mcp_prompts.size());
  for (const auto& tmpl : resources_.templates) {
    prompts.push_back("/" + tmpl.name);
  }
  for (const auto& prompt : resources_.mcp_prompts) {
    prompts.push_back("/" + prompt.command);
  }
  print_wrapped("[Prompts]", prompts);

  if (runtime_.tools != nullptr) {
    const auto specs = runtime_.tools->all_specs();
    std::size_t mcp = 0;
    std::size_t deferred = 0;
    for (const auto& spec : specs) {
      if (spec.name.rfind("mcp__", 0) == 0) {
        ++mcp;
        if (!runtime_.tools->is_active(spec.name)) {
          ++deferred;
        }
      }
    }
    if (mcp > 0) {
      emit_line(paint("[Tools]", c_accent()));
      std::string line = "  " + std::to_string(specs.size() - mcp) + " built-in, " +
                         std::to_string(mcp) + " MCP";
      if (deferred > 0) {
        line += " (" + std::to_string(deferred) + " deferred)";
      }
      emit_line(paint(line, c_dim()));
    }
  }
  emit_line("");
}

void App::print_startup() {
  std::string header = paint("pith", c_accent()) + paint(" 0.1.0  \u00b7  ", c_dim()) +
                       paint(runtime_.model.provider + "/" + model_, c_dim()) +
                       paint("  \u00b7  ", c_dim()) + cwd_.native();
  const std::string name = session_.session_name();
  if (!name.empty()) {
    header += paint("  \u00b7  ", c_dim()) + name;
  }
  emit_line(header);
  emit_line(paint(
      "Esc 中止  \u00b7  Ctrl-C 清空  \u00b7  Ctrl-D 退出  \u00b7  / 命令  \u00b7  @ 文件  \u00b7  ! bash",
      c_dim()));
  if (!runtime_.project_trusted && runtime_.project_has_local_resources && !trust_prompt_active_) {
    emit_line(paint("项目本地资源未信任，已跳过；执行 /trust 后重启生效", c_warning()));
  }
  print_resources();
}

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

  if (!completion_.items.empty()) {
    const std::size_t visible = std::min<std::size_t>(completion_.items.size(), 6);
    completion_.selected = std::min(completion_.selected, completion_.items.size() - 1);
    const std::size_t first =
        completion_.selected >= visible ? completion_.selected - visible + 1 : 0;
    const std::size_t last = std::min(completion_.items.size(), first + visible);
    for (std::size_t i = first; i < last; ++i) {
      const bool selected = i == completion_.selected;
      const auto& item = completion_.items[i];
      std::string line = std::string{" "} + (selected ? "\u2192 " : "  ") + item.label;
      if (!item.description.empty()) {
        line += "  " + item.description;
      }
      push(paint(clip_display(line, width), selected ? c_accent() : c_dim()),
           FooterHit{FooterHit::Kind::Completion, i});
    }
    push(paint("  (" + std::to_string(completion_.selected + 1) + "/" +
                   std::to_string(completion_.items.size()) + ")",
               c_dim()));
  }

  if (model_picker_.active) {
    push(paint(clip_display(" Filter: " + model_picker_.query, width), c_dim()));
    if (model_picker_.items.empty()) {
      push(paint("  (no matches)", c_dim()));
    } else {
      const std::size_t visible = std::min<std::size_t>(model_picker_.items.size(), 8);
      model_picker_.selected = std::min(model_picker_.selected, model_picker_.items.size() - 1);
      const std::size_t first =
          model_picker_.selected >= visible ? model_picker_.selected - visible + 1 : 0;
      const std::size_t last = std::min(model_picker_.items.size(), first + visible);
      for (std::size_t i = first; i < last; ++i) {
        const auto* item = model_picker_.items[i];
        const bool selected = i == model_picker_.selected;
        const bool current =
            item->provider == runtime_.model.provider && item->id == runtime_.model.id;
        std::string line = std::string{" "} + (selected ? "\u2192 " : "  ") +
                           (current ? "* " : "  ") + item->provider + "/" + item->id + "  " +
                           provider::format_token_count(item->context_window);
        push(paint(clip_display(line, width),
                   selected ? c_accent() : (current ? c_success() : c_dim())),
             FooterHit{FooterHit::Kind::Model, i});
      }
      push(paint("  (" + std::to_string(model_picker_.selected + 1) + "/" +
                     std::to_string(model_picker_.items.size()) + ")",
                 c_dim()));
    }
  }

  if (session_picker_.active) {
    if (session_picker_.renaming) {
      push(paint(clip_display(" Rename: " + session_picker_.rename_buffer, width), c_accent()));
      push(paint(clip_display(" Enter 保存  \u00b7  Esc 取消", width), c_dim()));
    } else {
      push(paint(clip_display(
                     " Ctrl-R 重命名  \u00b7  Ctrl-D 删除  \u00b7  Ctrl-S 排序  \u00b7  Ctrl-P 路径  \u00b7  Esc 取消",
                     width),
                 c_dim()));
      push(paint(clip_display(" Filter: " + session_picker_.query, width), c_dim()));
    }
    if (session_picker_.items.empty()) {
      push(paint("  (no matches)", c_dim()));
    } else {
      const std::size_t visible = std::min<std::size_t>(session_picker_.items.size(), 8);
      session_picker_.selected =
          std::min(session_picker_.selected, session_picker_.items.size() - 1);
      const std::size_t first =
          session_picker_.selected >= visible ? session_picker_.selected - visible + 1 : 0;
      const std::size_t last = std::min(session_picker_.items.size(), first + visible);
      for (std::size_t i = first; i < last; ++i) {
        const auto& item = session_picker_.items[i];
        const bool selected = i == session_picker_.selected;
        const bool current = item.path == runtime_.session_path;
        const std::string label =
            session_picker_.show_path
                ? item.path.native()
                : (item.name.empty() ? item.path.filename().native() : item.name);
        std::string line =
            std::string{" "} + (selected ? "\u2192 " : "  ") + (current ? "* " : "  ") + label;
        push(paint(clip_display(line, width),
                   selected ? c_accent() : (current ? c_success() : c_dim())),
             FooterHit{FooterHit::Kind::Session, i});
      }
      push(paint("  (" + std::to_string(session_picker_.selected + 1) + "/" +
                     std::to_string(session_picker_.items.size()) + ")",
                 c_dim()));
    }
  }

  if (tree_picker_.active) {
    push(paint(clip_display(
                   " Enter 切换并总结  \u00b7  Tab 直接切换  \u00b7  Ctrl-\u2190/\u2192 折叠/展开  \u00b7  Ctrl-D/T/U/L/A 过滤  \u00b7  Alt-L 标签  \u00b7  Alt-T 时间戳  \u00b7  Esc 取消",
                   width),
               c_dim()));
    if (tree_picker_.labeling) {
      push(paint(clip_display(" Label: " + tree_picker_.label_buffer, width), c_accent()));
    }
    push(paint(clip_display(" Filter: " + tree_picker_.query, width), c_dim()));
    if (tree_picker_.items.empty()) {
      push(paint("  (no matches)", c_dim()));
    } else {
      const std::size_t visible = std::min<std::size_t>(tree_picker_.items.size(), 8);
      tree_picker_.selected = std::min(tree_picker_.selected, tree_picker_.items.size() - 1);
      const std::size_t first =
          tree_picker_.selected >= visible ? tree_picker_.selected - visible + 1 : 0;
      const std::size_t last = std::min(tree_picker_.items.size(), first + visible);
      std::string current_leaf;
      if (const auto leaf = session_.active_leaf()) {
        current_leaf = std::string{*leaf};
      }
      for (std::size_t i = first; i < last; ++i) {
        const auto& item = tree_picker_.items[i];
        const bool selected = i == tree_picker_.selected;
        const bool current = item.id == current_leaf;
        std::string label_prefix;
        if (const auto found = tree_picker_.labels.find(item.id);
            found != tree_picker_.labels.end()) {
          label_prefix = "[" + found->second;
          if (tree_picker_.show_label_time) {
            if (const auto stamp = tree_picker_.label_timestamps.find(item.id);
                stamp != tree_picker_.label_timestamps.end() && !stamp->second.empty()) {
              label_prefix += " @" + stamp->second;
            }
          }
          label_prefix += "] ";
        }
        std::string line = std::string{" "} + (selected ? "\u2192 " : "  ") +
                           std::string(std::min<std::size_t>(item.depth, 16) * 2, ' ') +
                           (item.has_children
                                ? (tree_picker_.collapsed.contains(item.id) ? "\u25b8 " : "\u25be ")
                                : "  ") +
                           (current ? "* " : "") + item.id + "  " + label_prefix + item.preview;
        push(paint(clip_display(line, width),
                   selected ? c_accent() : (current ? c_success() : c_dim())),
             FooterHit{FooterHit::Kind::Tree, i});
      }
      push(paint("  (" + std::to_string(tree_picker_.selected + 1) + "/" +
                     std::to_string(tree_picker_.items.size()) + ")  filter=" +
                     (tree_picker_.filter == TreePicker::Filter::NoTools
                          ? "no-tools"
                          : tree_picker_.filter == TreePicker::Filter::UserOnly
                                ? "user"
                                : tree_picker_.filter == TreePicker::Filter::LabeledOnly ? "labeled"
                                                                                        : "all"),
                 c_dim()));
    }
  }

  if (login_picker_.active) {
    if (login_picker_.entering_key) {
      push(paint(clip_display(" API key for " + login_picker_.provider + ": " +
                                  std::string(login_picker_.key.size(), '*'),
                              width),
                 c_accent()));
      push(paint(clip_display(" Enter 保存  \u00b7  Esc 取消", width), c_dim()));
    } else {
      push(paint(clip_display(" \u2191/\u2193 选择 provider  \u00b7  Enter 输入 API key  \u00b7  Esc 取消",
                              width),
                 c_dim()));
      const std::size_t visible = std::min<std::size_t>(login_picker_.providers.size(), 10);
      login_picker_.selected =
          std::min(login_picker_.selected, login_picker_.providers.size() - 1);
      const std::size_t first =
          login_picker_.selected >= visible ? login_picker_.selected - visible + 1 : 0;
      const std::size_t last =
          std::min(login_picker_.providers.size(), first + visible);
      for (std::size_t i = first; i < last; ++i) {
        const bool selected = i == login_picker_.selected;
        if (selected) {
          push(paint(clip_display(" \u2192 " + login_picker_.providers[i], width), c_accent()));
        } else {
          push(paint(clip_display("   " + login_picker_.providers[i], width), c_dim()));
        }
      }
      push(paint("  (" + std::to_string(login_picker_.selected + 1) + "/" +
                     std::to_string(login_picker_.providers.size()) + ")",
                 c_dim()));
    }
  }

  if (settings_picker_.active) {
    push(paint(clip_display(" \u2191/\u2193 选择  \u00b7  \u2190/\u2192 修改  \u00b7  Esc 关闭", width),
               c_dim()));
    for (std::size_t i = 0; i < settings_picker_.items.size(); ++i) {
      const auto& item = settings_picker_.items[i];
      const bool selected = i == settings_picker_.selected;
      const std::string value = item.values.empty()
                                    ? std::string{}
                                    : item.values[std::min(item.index, item.values.size() - 1)];
      std::string line =
          std::string{" "} + (selected ? "\u2192 " : "  ") + item.label + ": " + value;
      push(paint(clip_display(line, width), selected ? c_accent() : c_dim()),
           FooterHit{FooterHit::Kind::None, i});
    }
    push(paint("  (" + std::to_string(settings_picker_.selected + 1) + "/" +
                   std::to_string(settings_picker_.items.size()) + ")",
               c_dim()));
  }

  if (scoped_models_picker_.active) {
    push(paint(clip_display(
                   " Space/Enter 切换  \u00b7  Ctrl-A 全选  \u00b7  Ctrl-X 全不选  \u00b7  Ctrl-S 保存  \u00b7  Esc 取消",
                   width),
               c_dim()));
    const std::size_t visible = std::min<std::size_t>(scoped_models_picker_.items.size(), 10);
    scoped_models_picker_.selected = std::min(
        scoped_models_picker_.selected, scoped_models_picker_.items.size() - 1);
    const std::size_t first = scoped_models_picker_.selected >= visible
                                  ? scoped_models_picker_.selected - visible + 1
                                  : 0;
    const std::size_t last =
        std::min(scoped_models_picker_.items.size(), first + visible);
    for (std::size_t i = first; i < last; ++i) {
      const auto& item = scoped_models_picker_.items[i];
      const bool selected = i == scoped_models_picker_.selected;
      const bool current = item.info->provider == runtime_.model.provider &&
                           item.info->id == runtime_.model.id;
      std::string line = std::string{" "} + (selected ? "\u2192 " : "  ") +
                         (item.enabled ? "[x] " : "[ ] ") +
                         (current ? "* " : "  ") + item.info->provider + "/" + item.info->id;
      push(paint(clip_display(line, width),
                 selected ? c_accent() : (current ? c_success() : c_dim())));
    }
    std::size_t enabled = 0;
    for (const auto& item : scoped_models_picker_.items) {
      if (item.enabled) {
        ++enabled;
      }
    }
    push(paint("  (" + std::to_string(enabled) + "/" +
                   std::to_string(scoped_models_picker_.items.size()) + " enabled)",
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

  std::string cwd_line = cwd_.native();
  // 运行中 worker 可能 append entry，session_name() 不是线程安全的快照。
  const std::string session_name = running_ ? std::string{} : session_.session_name();
  if (!session_name.empty()) {
    cwd_line += "  \u00b7  " + session_name;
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
  if (text.empty()) {
    return;
  }
  fullscreen_pending_.append(text);
  std::size_t start = 0;
  while (true) {
    const std::size_t newline = fullscreen_pending_.find('\n', start);
    if (newline == std::string::npos) {
      break;
    }
    std::string line = fullscreen_pending_.substr(start, newline - start);
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    fullscreen_lines_.push_back(std::move(line));
    start = newline + 1;
  }
  if (start > 0) {
    fullscreen_pending_.erase(0, start);
  }
  if (fullscreen_lines_.size() > kMaxTranscriptLines) {
    const std::size_t erased = fullscreen_lines_.size() - kMaxTranscriptLines;
    fullscreen_lines_.erase(
        fullscreen_lines_.begin(),
        fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(erased));
    adjust_prompt_lines(erased);
    if (tool_stream_start_line_ >= erased) {
      tool_stream_start_line_ -= erased;
    } else {
      tool_stream_start_line_ = 0;
    }
  }
  at_line_start_ = fullscreen_pending_.empty();
}

void App::scroll_fullscreen(int lines) {
  if (!fullscreen_) {
    return;
  }
  const auto delta = static_cast<long long>(lines);
  auto next = static_cast<long long>(scroll_offset_) + delta;
  if (next < 0) {
    next = 0;
  }
  scroll_offset_ = static_cast<std::size_t>(next);
}

void App::adjust_prompt_lines(std::size_t erased) {
  if (erased == 0) {
    return;
  }
  for (auto& line : prompt_lines_) {
    line = line >= erased ? line - erased : 0;
  }
}

void App::jump_prompt(int direction) {
  if (!fullscreen_ || prompt_lines_.empty()) {
    emit_line(paint("\u00b7 没有用户消息可跳转", c_dim()));
    ensure_blank_line();
    return;
  }
  const std::size_t top = viewport_start_;
  std::size_t target = top;
  if (direction < 0) {
    for (const std::size_t line : prompt_lines_) {
      if (line < top) {
        target = line;
      } else {
        break;
      }
    }
    if (target == top) {
      target = prompt_lines_.front();
    }
  } else {
    bool found = false;
    for (const std::size_t line : prompt_lines_) {
      if (line > top) {
        target = line;
        found = true;
        break;
      }
    }
    if (!found) {
      target = prompt_lines_.back();
    }
  }
  const std::size_t total = fullscreen_lines_.size();
  const std::size_t viewport = viewport_height_ > 0 ? viewport_height_ : terminal_height();
  const std::size_t max_offset = total > viewport ? total - viewport : 0;
  const std::size_t clamped = std::min(target, max_offset);
  scroll_offset_ = total > viewport ? total - viewport - clamped : 0;
  render_fullscreen();
}

void App::render_fullscreen() {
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

  const bool has_pending = !fullscreen_pending_.empty();
  const std::size_t total = fullscreen_lines_.size() + (has_pending ? 1 : 0);
  const std::size_t max_offset = total > viewport ? total - viewport : 0;
  if (scroll_offset_ > max_offset) {
    scroll_offset_ = max_offset;
  }
  const std::size_t start = total > viewport ? total - viewport - scroll_offset_ : 0;
  viewport_start_ = start;
  viewport_height_ = viewport;

  std::cout << "\x1b[?25l";
  if (!fullscreen_images_.empty()) {
    std::cout << kitty_delete_all_sequence();
    for (auto& image : fullscreen_images_) {
      image.transmitted = false;
    }
  }
  for (std::size_t row = 0; row < viewport; ++row) {
    const std::size_t index = start + row;
    std::string_view line;
    if (index < fullscreen_lines_.size()) {
      line = fullscreen_lines_[index];
    } else if (index == fullscreen_lines_.size() && has_pending) {
      line = fullscreen_pending_;
    }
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
    std::cout << "\x1b[" << (row + 1) << ";1H\x1b[2K" << crop_ansi(rendered, width);
  }
  for (std::size_t i = 0; i < footer.size(); ++i) {
    std::cout << "\x1b[" << (viewport + 1 + i) << ";1H\x1b[2K" << crop_ansi(footer[i], width);
  }
  if (total > viewport && viewport > 1 && width > 4) {
    const std::size_t thumb_len =
        std::max<std::size_t>(1, viewport * viewport / std::max<std::size_t>(total, 1));
    const std::size_t thumb_start =
        max_offset > 0 ? start * (viewport - thumb_len) / max_offset : 0;
    std::cout << "\x1b[?7l";
    for (std::size_t row = 0; row < viewport; ++row) {
      const bool thumb = row >= thumb_start && row < thumb_start + thumb_len;
      std::cout << "\x1b[" << (row + 1) << ";" << width << "H"
                << (thumb ? paint("\u2588", c_accent()) : paint("\u2502", c_dim()));
    }
    std::cout << "\x1b[?7h";
  }
  if (!fullscreen_images_.empty() && viewport > 0) {
    const std::size_t image_width =
        std::min<std::size_t>(40, width > 2 ? width - 2 : 1);
    for (auto& image : fullscreen_images_) {
      if (image.start_line >= start + viewport ||
          image.start_line + image.height <= start) {
        continue;
      }
      const std::size_t row =
          image.start_line >= start ? image.start_line - start + 1 : 1;
      const std::size_t image_height =
          std::min(std::max<std::size_t>(1, image.height), viewport - row + 1);
      if (!image.transmitted) {
        std::cout << kitty_transmit_sequence(image.base64, image.id);
        image.transmitted = true;
      }
      std::cout << "\x1b[" << row << ";1H"
                << kitty_place_sequence(image.id, image_width, image_height);
    }
  }
  const std::size_t input_row = viewport + 2 + cursor_row;
  std::cout << "\x1b[" << input_row << ";" << (cursor_column + 1) << "H\x1b[?25h";
  std::cout.flush();
  at_line_start_ = false;
}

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

  std::string error;
  const auto save = [&](std::string_view key, const provider::Json& json_value) {
    if (!context::save_setting(runtime_.agent_dir, key, json_value, error)) {
      emit_line(paint("\u2717 " + error, c_error()));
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
  std::string error;
  if (!context::save_setting(runtime_.agent_dir, "models", patterns, error)) {
    emit_line(paint("\u2717 " + error, c_error()));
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
  std::string error;
  if (!auth::save_auth_api_key(runtime_.agent_dir, login_picker_.provider, login_picker_.key,
                              error)) {
    emit_line(paint("\u2717 保存失败: " + error, c_error()));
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
  std::string error;
  if (!auth::remove_auth_provider(runtime_.agent_dir, provider, error)) {
    emit_line(paint("\u2717 移除失败: " + error, c_error()));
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
      scroll_offset_ = fullscreen_lines_.size();
      render_fullscreen();
    }
  } else if (match("tui.altScreen.bottom")) {
    if (fullscreen_) {
      scroll_offset_ = 0;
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
    if (start > fullscreen_lines_.size()) {
      continue;
    }
    const std::size_t end = std::min(start + block.line_count, fullscreen_lines_.size());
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
      fullscreen_lines_.erase(fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(start),
                              fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(end));
      fullscreen_lines_.insert(fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(start),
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
    if (fullscreen_lines_.size() > kMaxTranscriptLines) {
      const std::size_t erased = fullscreen_lines_.size() - kMaxTranscriptLines;
      fullscreen_lines_.erase(fullscreen_lines_.begin(),
                              fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(erased));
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
    const std::size_t start = std::min(block.start_line, fullscreen_lines_.size());
    const std::size_t end = std::min(start + block.line_count, fullscreen_lines_.size());
    {
      std::lock_guard lock(io_);
      fullscreen_lines_.erase(fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(start),
                              fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(end));
      fullscreen_lines_.insert(fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(start),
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
    for (auto& prompt : prompt_lines_) {
      if (prompt >= end) {
        prompt = shift(prompt);
      }
    }
    if (tool_stream_start_line_ >= end) {
      tool_stream_start_line_ = shift(tool_stream_start_line_);
    }

    if (fullscreen_lines_.size() > kMaxTranscriptLines) {
      const std::size_t erased = fullscreen_lines_.size() - kMaxTranscriptLines;
      std::lock_guard lock(io_);
      fullscreen_lines_.erase(fullscreen_lines_.begin(),
                              fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(erased));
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
    std::size_t start = std::min(last_tool_output_.start_line, fullscreen_lines_.size());
    const std::size_t end =
        std::min(start + last_tool_output_.line_count, fullscreen_lines_.size());
    fullscreen_lines_.erase(fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(start),
                            fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(end));
    fullscreen_lines_.insert(fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(start),
                             block.begin(), block.end());
    std::size_t erased = 0;
    if (fullscreen_lines_.size() > kMaxTranscriptLines) {
      erased = fullscreen_lines_.size() - kMaxTranscriptLines;
      fullscreen_lines_.erase(fullscreen_lines_.begin(),
                              fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(erased));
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
    if (line >= fullscreen_lines_.size()) {
      break;
    }
    const std::string plain = strip_ansi(fullscreen_lines_[line]);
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
        const std::size_t line = viewport_start_ + static_cast<std::size_t>(event.y) - 1;
        selection_.end_line = std::min(line, fullscreen_lines_.size());
        selection_.end_col = event.x > 0 ? static_cast<std::size_t>(event.x - 1) : 0;
        render_fullscreen();
      }
    }
    return;
  }

  const bool in_content =
      event.y > 0 && static_cast<std::size_t>(event.y) < footer_top_row_;
  const std::size_t content_line =
      in_content ? viewport_start_ + static_cast<std::size_t>(event.y) - 1 : 0;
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
      selection_.start_line = std::min(content_line, fullscreen_lines_.size());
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
    if (!toggle_tool_block_at(line) && scroll_offset_ > 0) {
      scroll_offset_ = 0;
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
  std::string error;
  if (!context::save_project_trust(runtime_.agent_dir, cwd_, yes, error)) {
    emit_line(paint("\u2717 " + error, c_error()));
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
  search_.matches = search_transcript(fullscreen_lines_, search_.query);
  if (search_.matches.empty()) {
    search_.selected = 0;
  } else if (search_.selected >= search_.matches.size()) {
    search_.selected = search_.matches.size() - 1;
  }
}

void App::jump_to_search() {
  if (search_.matches.empty()) {
    scroll_offset_ = 0;
    return;
  }
  const std::size_t line = search_.matches[search_.selected].line;
  const std::size_t height = terminal_height();
  // footer 行数：两条分隔线 + 查询行 + 最多 6 条结果 + cwd + status。
  const std::size_t footer_height = 4 + std::min<std::size_t>(search_.matches.size(), 6) + 1;
  const std::size_t viewport = height > footer_height ? height - footer_height : 1;
  const std::size_t total = fullscreen_lines_.size();
  const std::size_t max_start = total > viewport ? total - viewport : 0;
  std::size_t start = line > viewport / 2 ? line - viewport / 2 : 0;
  start = std::min(start, max_start);
  scroll_offset_ = max_start > start ? max_start - start : 0;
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
      scroll_offset_ = fullscreen_lines_.size();
      render_fullscreen();
    }
  } else if (match("tui.altScreen.bottom")) {
    if (fullscreen_) {
      scroll_offset_ = 0;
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

void App::request_footer_redraw() {
  // fullscreen 的 footer 由 render_fullscreen 维护；regular 模式只在用户
  // 开始输入后重绘，避免无谓的逐 token 刷屏。
  if (fullscreen_ || !running_ || !steerable_.load(std::memory_order_relaxed) ||
      !steering_active_.load(std::memory_order_relaxed)) {
    return;
  }
  // 半行输出中重绘 footer 会插入换行，破坏流式文本；等行结束再画。
  {
    std::lock_guard lock(io_);
    if (!at_line_start_) {
      return;
    }
  }
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();
}

void App::flush_thinking(bool force) {
  if (thinking_pending_.empty()) {
    return;
  }
  std::string out;
  std::size_t start = 0;
  while (true) {
    const std::size_t newline = thinking_pending_.find('\n', start);
    if (newline == std::string::npos) {
      break;
    }
    out.append(thinking_pending_, start, newline - start + 1);
    start = newline + 1;
  }
  if (force && start < thinking_pending_.size()) {
    out.append(thinking_pending_, start, std::string::npos);
    out.push_back('\n');
    start = thinking_pending_.size();
  }
  if (start > 0) {
    thinking_pending_.erase(0, start);
  }
  // 逐行输出，显式加一个空格缩进，不依赖渲染过程中的 at_line_start_ 状态。
  std::size_t pos = 0;
  while (pos < out.size()) {
    const std::size_t newline = out.find('\n', pos);
    if (newline == std::string::npos) {
      break;
    }
    const std::string line = out.substr(pos, newline - pos);
    emit_line(line.empty() ? std::string{} : paint(" " + line, c_dim()));
    pos = newline + 1;
  }
}

void App::show_working() {
  working_ = true;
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
  std::cout << paint("\u280b Working", c_dim()) << std::flush;
  working_line_ = true;
  at_line_start_ = false;
}

void App::clear_working_locked() {
  working_ = false;
  if (fullscreen_) {
    return;
  }
  if (!working_line_) {
    return;
  }
  std::cout << "\r\x1b[2K";
  working_line_ = false;
  at_line_start_ = true;
}

void App::emit_text(std::string_view text) {
  if (text.empty()) {
    return;
  }
  if (fullscreen_) {
    {
      std::lock_guard lock(io_);
      append_fullscreen(text);
    }
    if (text.find('\n') != std::string_view::npos) {
      render_fullscreen();
    }
    return;
  }
  std::lock_guard lock(io_);
  erase_footer_locked();
  std::cout << text;
  std::cout.flush();
  at_line_start_ = text.back() == '\n';
}

void App::emit_indented(std::string_view text, const char* color) {
  if (text.empty()) {
    return;
  }
  std::string out;
  out.reserve(text.size() + 8);
  {
    std::lock_guard lock(io_);
    // 先擦掉 footer：footer 顶行本身是上一段输出的新行，擦除后才是真正的行首。
    erase_footer_locked();
    bool line_start = at_line_start_;
    for (char c : text) {
      if (line_start && c != '\n') {
        out.push_back(' ');
        line_start = false;
      }
      out.push_back(c);
      if (c == '\n') {
        line_start = true;
      }
    }
    const bool ends_with_newline = !out.empty() && out.back() == '\n';
    if (color != nullptr) {
      out = paint(out, color);
    }
    at_line_start_ = ends_with_newline;
    if (fullscreen_) {
      append_fullscreen(out);
    } else {
      std::cout << out;
      std::cout.flush();
    }
  }
  if (fullscreen_ && text.find('\n') != std::string_view::npos) {
    render_fullscreen();
  }
}

void App::emit_line(const std::string& text) {
  if (fullscreen_) {
    {
      std::lock_guard lock(io_);
      append_fullscreen(text);
      append_fullscreen("\n");
    }
    render_fullscreen();
    return;
  }
  std::lock_guard lock(io_);
  erase_footer_locked();
  std::cout << text << '\n';
  std::cout.flush();
  at_line_start_ = true;
}

void App::ensure_newline() {
  if (fullscreen_) {
    bool changed = false;
    {
      std::lock_guard lock(io_);
      if (!at_line_start_) {
        append_fullscreen("\n");
        at_line_start_ = true;
        changed = true;
      }
    }
    if (changed) {
      render_fullscreen();
    }
    return;
  }
  std::lock_guard lock(io_);
  erase_footer_locked();
  if (!at_line_start_) {
    std::cout << '\n';
    at_line_start_ = true;
  }
  std::cout.flush();
}

void App::ensure_blank_line() {
  if (fullscreen_) {
    {
      std::lock_guard lock(io_);
      if (!at_line_start_) {
        append_fullscreen("\n");
      }
      append_fullscreen("\n");
      at_line_start_ = true;
    }
    render_fullscreen();
    return;
  }
  std::lock_guard lock(io_);
  erase_footer_locked();
  if (!at_line_start_) {
    std::cout << '\n';
  }
  std::cout << '\n';
  std::cout.flush();
  at_line_start_ = true;
}

void App::notify_abort() {
  if (abort_notified_) {
    return;
  }
  abort_notified_ = true;
  if (fullscreen_) {
    std::lock_guard lock(io_);
    if (!at_line_start_) {
      append_fullscreen("\n");
    }
    append_fullscreen(paint("正在中止\u2026", c_warning()) + "\n");
    at_line_start_ = true;
    prompt_dirty_.store(true, std::memory_order_relaxed);
    wake_main();
    return;
  }
  std::lock_guard lock(io_);
  erase_footer_locked();
  if (!at_line_start_) {
    std::cout << '\n';
  }
  std::cout << paint("正在中止\u2026", c_warning()) << '\n';
  std::cout.flush();
  at_line_start_ = true;
}

void App::submit() {
  bool command_handled = false;
  struct RefreshFooter {
    App& app;
    bool& handled;
    ~RefreshFooter() {
      if (handled && !app.running_) {
        app.ensure_blank_line();
      }
      app.prompt_dirty_.store(true, std::memory_order_relaxed);
      app.wake_main();
    }
  } refresh{*this, command_handled};

  if (editor_.empty() && pending_images_.empty()) {
    return;
  }
  std::string text = editor_.take();
  completion_ = CompletionState{};
  scroll_offset_ = 0;
  const std::string command = trim_copy(text);
  if (command == "/exit" || command == "/quit") {
    quit_ = true;
    return;
  }

  // 多行输入逐行回显，保持与编辑区一致的结构。
  std::string echoed;
  echoed.reserve(text.size() + 8);
  std::size_t echo_start = 0;
  while (true) {
    const std::size_t newline = text.find('\n', echo_start);
    const std::size_t echo_end = newline == std::string::npos ? text.size() : newline;
    echoed += " ";
    echoed.append(text, echo_start, echo_end - echo_start);
    if (newline == std::string::npos) {
      break;
    }
    echoed.push_back('\n');
    echo_start = newline + 1;
  }
  const std::size_t prompt_line = fullscreen_ ? fullscreen_lines_.size() : 0;
  emit_line(echoed);
  if (fullscreen_) {
    prompt_lines_.push_back(prompt_line);
    if (prompt_lines_.size() > 500) {
      prompt_lines_.erase(prompt_lines_.begin(),
                          prompt_lines_.begin() + static_cast<std::ptrdiff_t>(prompt_lines_.size() - 500));
    }
  }
  for (const auto& image : pending_images_) {
    emit_line(paint(" [image: " + image.value("mimeType", std::string{"image/png"}) + ", " +
                        std::to_string(image.value("bytes", std::size_t{0})) + " bytes]",
                    c_dim()));
  }
  if (show_images_ && !fullscreen_ && !pending_images_.empty()) {
    const ImageProtocol protocol = detect_image_protocol();
    const std::size_t width =
        std::min<std::size_t>(40, usable_width() > 4 ? usable_width() - 4 : 1);
    for (const auto& image : pending_images_) {
      const std::string mime = image.value("mimeType", std::string{"image/png"});
      const std::string data = image.value("data", std::string{});
      const std::string sequence = inline_image_sequence(protocol, mime, data, width);
      if (!sequence.empty()) {
        emit_line(sequence);
        emit_line("");
      }
    }
  }
  if (show_images_ && fullscreen_ && !pending_images_.empty() &&
      std::getenv("PITH_FULLSCREEN_IMAGES") != nullptr &&
      std::string_view{std::getenv("PITH_FULLSCREEN_IMAGES")} == "1" &&
      std::getenv("TMUX") == nullptr && detect_image_protocol() == ImageProtocol::Kitty) {
    for (const auto& image : pending_images_) {
      if (image.value("mimeType", std::string{"image/png"}) != "image/png") {
        continue;
      }
      const std::string data = image.value("data", std::string{});
      if (data.empty()) {
        continue;
      }
      FullscreenImage block;
      block.height = 10;
      block.id = next_image_id_++;
      block.base64 = data;
      {
        std::lock_guard lock(io_);
        block.start_line = fullscreen_lines_.size();
        for (std::size_t row = 0; row < block.height; ++row) {
          fullscreen_lines_.emplace_back();
        }
      }
      fullscreen_images_.push_back(std::move(block));
    }
    render_fullscreen();
  }
  ensure_blank_line();

  if (command == "/image" || command.rfind("/image ", 0) == 0) {
    if (command.size() <= 6) {
      emit_line(
          paint("已附加 " + std::to_string(pending_images_.size()) + " 张图片；用法 /image <path>",
                c_dim()));
    } else if (!runtime_.model.image_input) {
      emit_line(paint("\u2717 当前模型不支持图片输入", c_error()));
    } else if (pending_images_.size() >= 8) {
      emit_line(paint("\u2717 一次最多附加 8 张图片", c_error()));
    } else {
      std::filesystem::path path = trim_copy(command.substr(7));
      if (path.is_relative()) {
        path = cwd_ / path;
      }
      std::string error;
      const auto image = base::read_image_file(path, error);
      if (!image) {
        emit_line(paint("\u2717 " + error, c_error()));
      } else {
        pending_images_.push_back(agent::Json{{"type", "image"},
                                              {"mimeType", image->mime},
                                              {"data", image->base64},
                                              {"bytes", image->bytes}});
        emit_line(paint("\u2713 image attached: " + image->mime + ", " +
                            std::to_string(image->bytes) + " bytes",
                        c_success()));
      }
    }
    command_handled = true;
    return;
  }

  if (command == "/session") {
    const std::int64_t tokens = loop_.estimated_context_tokens();
    const std::int64_t window = loop_.options().compaction.context_window;
    const int percent = window > 0 ? static_cast<int>(tokens * 100 / window) : 0;
    emit_line(paint(
        "messages=" + std::to_string(session_.message_count()) + "  \u00b7  context\u2248" +
            std::to_string(tokens) + "/" + std::to_string(window) + " (" + std::to_string(percent) +
            "%)  \u00b7  auto-compact=" + (loop_.options().compaction.enabled ? "on" : "off"),
        c_dim()));
    command_handled = true;
    return;
  }

  if (command == "/search" || command.rfind("/search ", 0) == 0) {
    if (!fullscreen_) {
      emit_line(paint("\u2717 transcript 搜索仅支持 fullscreen 模式", c_error()));
    } else {
      open_search(command.size() > 8 ? trim_copy(command.substr(8)) : "");
    }
    command_handled = true;
    return;
  }

  if (command == "/export" || command.rfind("/export ", 0) == 0) {
    std::string raw = command.size() > 7 ? trim_copy(command.substr(7)) : std::string{};
    if (!raw.empty() && (raw.front() == '"' || raw.front() == '\'')) {
      const char quote = raw.front();
      raw.erase(0, 1);
      const std::size_t close = raw.find(quote);
      if (close != std::string::npos) {
        raw.resize(close);
      }
    }
    if (raw == "~" || raw.rfind("~/", 0) == 0) {
      if (const char* home = std::getenv("HOME"); home != nullptr) {
        raw = std::string{home} + raw.substr(1);
      }
    }

    std::filesystem::path output;
    if (raw.empty()) {
      output = cwd_ / ("pith-session-" + runtime_.session_path.stem().native() + ".html");
    } else {
      output = raw;
      if (output.is_relative()) {
        output = cwd_ / output;
      }
    }

    try {
      if (output.extension() == ".jsonl") {
        std::error_code ec;
        std::filesystem::create_directories(output.parent_path(), ec);
        std::filesystem::copy_file(runtime_.session_path, output,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
          emit_line(paint("\u2717 导出失败: " + ec.message(), c_error()));
        } else {
          emit_line(paint("\u2713 Session exported to: " + output.native(), c_success()));
        }
      } else {
        const auto path = session::export_html(session_, output);
        emit_line(paint("\u2713 Session exported to: " + path.native(), c_success()));
      }
    } catch (const std::exception& e) {
      emit_line(paint("\u2717 导出失败: " + std::string{e.what()}, c_error()));
    }
    command_handled = true;
    return;
  }

  if (command == "/hotkeys") {
    emit_line(paint("Enter 提交  \u00b7  Ctrl-J/Shift-Enter 换行  \u00b7  Ctrl-D 退出",
                    c_dim()));
    emit_line(paint("\u2191/\u2193 多行移动/历史  \u00b7  \u2190/\u2192 移动  \u00b7  Ctrl-A/E 行首/行尾",
                    c_dim()));
    emit_line(paint("Alt-\u2190/\u2192 或 Alt-B/F 按词  \u00b7  Ctrl-K/U 删到行尾/行首", c_dim()));
    emit_line(paint("Ctrl-W/Alt-Backspace 删词  \u00b7  Ctrl-O 工具输出  \u00b7  Ctrl-T thinking 显隐",
                    c_dim()));
    emit_line(paint("Esc 中止  \u00b7  Ctrl-C 清空/双击退出  \u00b7  Ctrl-Z 挂起", c_dim()));
    emit_line(paint("Ctrl-P/Ctrl-Shift-P 切换模型  \u00b7  Ctrl-L 模型选择  \u00b7  Shift-Tab thinking",
                    c_dim()));
    emit_line(paint("运行中 Enter steering  \u00b7  Alt-Enter follow-up  \u00b7  Alt-Up 取回队列",
                    c_dim()));
    emit_line(paint("/ 命令  \u00b7  @ 文件补全  \u00b7  ! bash", c_dim()));
    emit_line(paint("Ctrl-F（空输入）或 /search 搜索 fullscreen transcript", c_dim()));
    if (fullscreen_) {
      emit_line(paint(
          "fullscreen：PgUp/PgDn 或滚轮翻阅  \u00b7  点击选择器条目  \u00b7  点击内容回到最新",
          c_dim()));
    }
    emit_line(paint("自定义键位：<agent-dir>/keybindings.json 或 --keybindings <path>", c_dim()));
    command_handled = true;
    return;
  }

  if (command == "/copy") {
    copy_last_message();
    command_handled = true;
    return;
  }

  if (command == "/changelog") {
    emit_line(paint("pith 0.1.0", c_accent()));
    emit_line(paint("  \u00b7 TUI: 多行编辑、bracketed paste、CSI-u/modifyOtherKeys", c_dim()));
    emit_line(paint("  \u00b7 队列: steering/follow-up/dequeue、逐条消费", c_dim()));
    emit_line(paint("  \u00b7 输出: 全局工具折叠、thinking 隐藏、滚动条、工具块点击", c_dim()));
    emit_line(paint("  \u00b7 会话: resume/tree/fork/import、树过滤/折叠/标签", c_dim()));
    emit_line(paint("  \u00b7 资源: skills/prompts/MCP、settings、scoped models、reload", c_dim()));
    emit_line(paint("  \u00b7 输入: Ctrl-V 剪贴板/拖放图片、鼠标拖选复制", c_dim()));
    command_handled = true;
    return;
  }

  if (command == "/bug" || command.rfind("/bug ", 0) == 0) {
    const std::string description =
        command.size() > 4 ? trim_copy(command.substr(4)) : std::string{};
    const auto path = cwd_ / ("pith-bug-" + local_timestamp() + ".md");
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
      emit_line(paint("\u2717 无法写入 " + path.native(), c_error()));
      command_handled = true;
      return;
    }
    out << "# pith bug report\n\n";
    out << "- version: 0.1.0\n";
    out << "- generated: " << local_timestamp() << "\n";
    out << "- cwd: " << cwd_.native() << "\n";
    out << "- provider: " << runtime_.model.provider << "\n";
    out << "- model: " << model_ << "\n";
    out << "- thinking: " << (loop_.options().thinking ? loop_.options().thinking_level : "off")
        << "\n";
    out << "- session: " << runtime_.session_path.native() << "\n";
    out << "- session-id: " << session_.header().id << "\n";
    out << "- messages: " << session_.message_count() << "\n";
    out << "- tools: ";
    if (runtime_.tools != nullptr) {
      bool first = true;
      for (const auto& spec : runtime_.tools->specs()) {
        if (!first) {
          out << ", ";
        }
        out << spec.name;
        first = false;
      }
    }
    out << "\n\n## description\n\n" << description << "\n";
    out.flush();
    if (!out) {
      emit_line(paint("\u2717 写入失败: " + path.native(), c_error()));
    } else {
      emit_line(paint("\u2713 已生成 " + path.native(), c_success()));
    }
    ensure_blank_line();
    command_handled = true;
    return;
  }

  if (command == "/share") {
    const auto path = std::filesystem::temp_directory_path() /
                      ("pith-share-" + session_.header().id + ".html");
    try {
      (void)session::export_html(session_, path);
    } catch (const std::exception& e) {
      emit_line(paint("\u2717 导出失败: " + std::string{e.what()}, c_error()));
      command_handled = true;
      return;
    }
    if (std::system("command -v gh >/dev/null 2>&1") == 0) {
      const std::string quoted = shell_quote(path.native());
      const std::string command_line =
          "gh gist create --desc 'pith session' " + quoted + " 2>/dev/null";
      std::string url;
      if (FILE* pipe = ::popen(command_line.c_str(), "r")) {
        char buffer[512];
        while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
          url += buffer;
        }
        const int status = ::pclose(pipe);
        while (!url.empty() && (url.back() == '\n' || url.back() == '\r')) {
          url.pop_back();
        }
        if (status == 0 && !url.empty()) {
          emit_line(paint("\u2713 " + url, c_success()));
          ensure_blank_line();
          command_handled = true;
          return;
        }
      }
    }
    emit_line(paint("\u00b7 未上传（缺少 gh 或上传失败）；本地 HTML: " + path.native(), c_warning()));
    ensure_blank_line();
    command_handled = true;
    return;
  }

  if (command == "/import" || command.rfind("/import ", 0) == 0) {
    std::string raw = command.size() > 7 ? trim_copy(command.substr(7)) : std::string{};
    if (!raw.empty() && (raw.front() == '"' || raw.front() == '\'')) {
      const char quote = raw.front();
      raw.erase(0, 1);
      const std::size_t close = raw.find(quote);
      if (close != std::string::npos) {
        raw.resize(close);
      }
    }
    if (raw.empty()) {
      emit_line(paint("\u2717 用法: /import <session.jsonl>", c_error()));
      command_handled = true;
      return;
    }
    std::filesystem::path source{raw};
    if (source.is_relative()) {
      source = cwd_ / source;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(source, ec)) {
      emit_line(paint("\u2717 文件不存在: " + source.native(), c_error()));
      command_handled = true;
      return;
    }
    try {
      (void)session::Session::load(source);
    } catch (const std::exception& e) {
      emit_line(paint("\u2717 不是有效会话: " + std::string{e.what()}, c_error()));
      command_handled = true;
      return;
    }
    std::filesystem::path dir = runtime_.session_path.parent_path();
    if (dir.empty()) {
      dir = runtime_.agent_dir / "sessions";
    }
    std::filesystem::path destination = dir / source.filename();
    if (destination != source && std::filesystem::exists(destination, ec)) {
      destination = dir / (source.stem().native() + "-imported-" +
                           session::generate_session_id() + ".jsonl");
    }
    if (destination != source) {
      std::filesystem::create_directories(dir, ec);
      std::filesystem::copy_file(source, destination,
                                 std::filesystem::copy_options::overwrite_existing, ec);
      if (ec) {
        emit_line(paint("\u2717 导入失败: " + ec.message(), c_error()));
        command_handled = true;
        return;
      }
    }
    session_action_ = SessionAction::Import;
    resume_path_ = destination;
    quit_ = true;
    command_handled = true;
    return;
  }

  if (command == "/login" || command.rfind("/login ", 0) == 0) {
    const std::string provider = command.size() > 6 ? trim_copy(command.substr(6)) : std::string{};
    if (provider.empty()) {
      open_login();
    } else {
      login_picker_.providers = {provider};
      login_picker_.selected = 0;
      login_picker_.active = true;
      begin_login_key();
      draw_footer();
    }
    command_handled = true;
    return;
  }

  if (command == "/logout" || command.rfind("/logout ", 0) == 0) {
    const std::string provider =
        command.size() > 8 ? trim_copy(command.substr(8)) : runtime_.model.provider;
    logout_provider(provider);
    command_handled = true;
    return;
  }

  if (command == "/reload") {
    session_action_ = SessionAction::Reload;
    quit_ = true;
    command_handled = true;
    return;
  }

  if (command == "/scoped-models") {
    open_scoped_models();
    command_handled = true;
    return;
  }

  if (command == "/settings") {
    open_settings();
    command_handled = true;
    return;
  }

  if (command == "/tools") {
    emit_line(paint("Tools:", c_accent()));
    if (runtime_.tools == nullptr || runtime_.tools->size() == 0) {
      emit_line(paint("  (none)", c_dim()));
    } else {
      for (const auto& spec : runtime_.tools->all_specs()) {
        const bool active = runtime_.tools->is_active(spec.name);
        emit_line(paint("  " + spec.name + (active ? "" : "  (deferred)"), c_dim()));
      }
    }
    command_handled = true;
    return;
  }

  if (command == "/trust" || command == "/untrust") {
    const bool trusted = command == "/trust";
    std::string error;
    if (context::save_project_trust(runtime_.agent_dir, runtime_.cwd, trusted, error)) {
      emit_line(paint(trusted ? "\u2713 project trusted; restart to load project resources"
                              : "\u2713 project untrusted; restart to skip project resources",
                      c_success()));
    } else {
      emit_line(paint("\u2717 " + error, c_error()));
    }
    command_handled = true;
    return;
  }

  if (text == "/name" || text.rfind("/name ", 0) == 0) {
    if (text == "/name") {
      const std::string current = session_.session_name();
      emit_line(paint("session name: " + (current.empty() ? std::string{"(unnamed)"} : current),
                      c_dim()));
    } else {
      const std::string name = trim_copy(text.substr(6));
      session_.append_session_info(name);
      emit_line(
          paint(name.empty() ? "\u2713 session name cleared" : "\u2713 session name \u2192 " + name,
                c_success()));
    }
    command_handled = true;
    return;
  }

  if (command == "/thinking" || command.rfind("/thinking ", 0) == 0) {
    std::string level = trim_copy(command.size() > 10 ? command.substr(10) : "");
    level = lower_copy(level);
    if (level.empty()) {
      emit_line(
          paint("当前 thinking: " +
                    std::string{loop_.options().thinking ? loop_.options().thinking_level : "off"},
                c_dim()));
      emit_line(paint("用法: /thinking <off|minimal|low|medium|high|xhigh|max>", c_dim()));
    } else if (!is_thinking_level(level)) {
      emit_line(paint("\u2717 未知 thinking 级别: " + level, c_error()));
    } else {
      apply_thinking_level(level);
    }
    command_handled = true;
    return;
  }

  if (command == "/tree") {
    open_tree_picker();
    return;
  }

  if (command == "/sessions") {
    const auto session_dir = runtime_.options.session_dir.empty() ? runtime_.agent_dir / "sessions"
                                                                  : runtime_.options.session_dir;
    const auto sessions = config::list_sessions(session_dir, runtime_.cwd);
    emit_line(paint("当前目录会话（* = 当前）", c_dim()));
    std::size_t shown = 0;
    for (auto it = sessions.rbegin(); it != sessions.rend() && shown < 20; ++it, ++shown) {
      const bool current = *it == runtime_.session_path;
      emit_line(paint(std::string{current ? "* " : "  "} + it->filename().native(),
                      current ? c_accent() : c_dim()));
    }
    emit_line(paint("使用 --session <id> 或 /resume 打开会话", c_dim()));
    command_handled = true;
    return;
  }

  if (command == "/resume") {
    open_session_picker();
    return;
  }

  if (command == "/new") {
    session_action_ = SessionAction::New;
    quit_ = true;
    return;
  }

  if (command == "/fork" || command == "/clone") {
    session_action_ = SessionAction::Fork;
    quit_ = true;
    return;
  }

  if (command == "/model" || command.rfind("/model ", 0) == 0) {
    if (command.size() <= 6) {
      open_model_picker();
      return;
    }
    std::string pattern = trim_copy(command.substr(7));
    provider::ModelInfo selected;
    std::string error;
    if (runtime_.switch_model(pattern, "", loop_.options(), selected, error)) {
      loop_.cancel_cache_warming();
      model_ = selected.id;
      emit_line(paint("\u2713 model \u2192 " + selected.provider + "/" + selected.id, c_success()));
    } else {
      emit_line(paint("\u2717 " + error, c_error()));
    }
    command_handled = true;
    return;
  }

  if (command == "/compact" || command.rfind("/compact ", 0) == 0) {
    std::string instructions;
    if (command.size() > 9) {
      instructions = trim_copy(command.substr(9));
    }
    loop_.compact(instructions, [this](const agent::AgentEvent& event) { render_event(event); });
    command_handled = true;
    return;
  }

  if (!command.empty() && command.front() == '!') {
    std::string shell_command = trim_copy(command.substr(1));
    if (shell_command.empty()) {
      emit_line(paint("\u2717 用法: !<bash command>", c_error()));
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
    worker_ = std::thread([this, shell_command] { run_shell(shell_command); });
    return;
  }

  std::string expand_error;
  if (auto expanded = context::expand_input(text, resources_, &expand_error)) {
    text = std::move(*expanded);
  } else if (!expand_error.empty()) {
    emit_line(paint("\u2717 " + expand_error, c_error()));
    editor_.set_text(text, text.size());
    command_handled = true;
    return;
  }

  running_ = true;
  steerable_.store(true, std::memory_order_relaxed);
  steering_active_.store(false, std::memory_order_relaxed);
  abort_notified_ = false;
  shell_abort_.store(false, std::memory_order_relaxed);
  loop_.clear_abort();
  if (worker_.joinable()) {
    worker_.join();
  }
  show_working();
  auto images = pending_images_;
  pending_images_.clear();
  worker_ = std::thread([this, text, images = std::move(images)] { run_agent(text, images); });
}

void App::run_shell(std::string command) {
  auto* bash = runtime_.tools != nullptr ? runtime_.tools->find("bash") : nullptr;
  if (bash == nullptr) {
    emit_line(paint("\u2717 bash 工具不可用", c_error()));
  } else {
    agent::ToolContext context;
    context.cwd = cwd_;
    context.abort = &shell_abort_;
    const auto started = std::chrono::steady_clock::now();
    const agent::ToolResult result = bash->execute(agent::Json{{"command", command}}, context);
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    emit_line(" " + format_tool_header("bash", agent::Json{{"command", command}}));
    emit_indented(format_output_preview(result.text), result.is_error ? c_error() : c_dim());
    ensure_newline();
    emit_line(paint(" Took " + format_duration(seconds), c_dim()));
    ensure_blank_line();
  }

  {
    std::lock_guard lock(io_);
    clear_working_locked();
  }
  steerable_.store(false, std::memory_order_relaxed);
  steering_active_.store(false, std::memory_order_relaxed);
  running_ = false;
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();
}

void App::run_agent(std::string text, std::vector<provider::Json> images) {
  const auto render = [this](const agent::AgentEvent& event) {
    render_event(event);
    request_footer_redraw();
  };

  agent::RunResult result = loop_.run(std::move(text), render, images);
  // 运行末尾仍有排队消息（例如 steering 恰好在收尾/AgentEnd 时到达）：
  // 重新入队并继续跑完，避免用户输入被静默丢弃。
  while (!result.aborted) {
    for (auto& pending : result.pending_steering) {
      loop_.steer(std::move(pending));
    }
    result.pending_steering.clear();
    if (loop_.queued_count() == 0) {
      break;
    }
    result = loop_.continue_run(render);
  }

  {
    std::lock_guard lock(io_);
    clear_working_locked();
  }
  steerable_.store(false, std::memory_order_relaxed);
  steering_active_.store(false, std::memory_order_relaxed);
  running_ = false;
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();
}

void App::render_event(const agent::AgentEvent& event) {
  using Kind = agent::AgentEvent::Kind;

  switch (event.kind) {
  case Kind::MessageStart:
    flush_thinking(true);
    last_delta_channel_.clear();
    markdown_.reset();
    break;
  case Kind::AutoRetryStart:
    emit_line(paint("\u00b7 自动重试 " + std::to_string(event.retry_attempt) + "/" +
                        std::to_string(loop_.options().auto_retry_max) + "（" +
                        std::to_string(event.retry_delay_ms) + "ms）: " + one_line(event.error),
                    c_warning()));
    break;
  case Kind::AutoRetryEnd:
    break;
  case Kind::MessageDelta:
    if (event.channel == "text") {
      flush_thinking(true);
      if (last_delta_channel_ == "thinking") {
        ensure_newline();
      }
      emit_text(markdown_.feed(event.text));
      last_delta_channel_ = "text";
    } else if (event.channel == "thinking") {
      if (hide_thinking_) {
        last_delta_channel_.clear();
      } else {
        if (last_delta_channel_ == "text") {
          ensure_newline();
        }
        thinking_pending_.append(event.text);
        flush_thinking(false);
        last_delta_channel_ = "thinking";
      }
    }
    break;
  case Kind::MessageEnd:
    flush_thinking(true);
    last_delta_channel_.clear();
    if (event.message.value("role", "") == "assistant") {
      ensure_newline();
      emit_text(markdown_.flush());
      markdown_.reset();
      ensure_blank_line();
    }
    break;
  case Kind::ToolStart: {
    flush_thinking(true);
    tool_stream_id_ = event.tool_call_id;
    tool_stream_pending_.clear();
    tool_stream_lines_ = 0;
    tool_streamed_ = false;
    tool_stream_truncated_ = false;
    last_delta_channel_.clear();
    emit_text(markdown_.flush());
    markdown_.reset();
    ensure_newline();
    const std::string header = format_tool_header(event.tool_name, event.tool_arguments);
    emit_line(" " + clip(one_line(header), usable_width() > 2 ? usable_width() - 2 : 40));
    tool_stream_start_line_ = fullscreen_ ? fullscreen_lines_.size() : 0;
    break;
  }
  case Kind::ToolUpdate: {
    if (event.tool_call_id != tool_stream_id_ || tool_stream_truncated_) {
      break;
    }
    tool_streamed_ = true;
    tool_stream_pending_.append(event.text);
    std::string ready;
    while (true) {
      const std::size_t newline = tool_stream_pending_.find('\n');
      if (newline == std::string::npos) {
        break;
      }
      ready.append(tool_stream_pending_, 0, newline + 1);
      tool_stream_pending_.erase(0, newline + 1);
    }
    if (!ready.empty()) {
      tool_stream_lines_ += static_cast<std::size_t>(std::count(ready.begin(), ready.end(), '\n'));
      emit_indented(ready, c_dim());
    }
    if (tool_stream_lines_ > 200 || tool_stream_pending_.size() > 64 * 1024) {
      tool_stream_truncated_ = true;
      tool_stream_pending_.clear();
      ensure_newline();
      emit_line(paint(" \u2026 (stream truncated)", c_dim()));
    }
    break;
  }
  case Kind::ToolEnd: {
    ensure_newline();
    const bool is_error = event.tool_message.value("isError", false);
    const std::string full = message_text(event.tool_message);
    const std::string preview = format_output_preview(full);
    const char* color = is_error ? c_error() : c_dim();

    if (tool_streamed_ && event.tool_call_id == tool_stream_id_) {
      if (!tool_stream_pending_.empty()) {
        emit_indented(tool_stream_pending_ + "\n", is_error ? c_error() : c_dim());
        tool_stream_pending_.clear();
      }
      ensure_newline();
      if (is_error) {
        std::string_view tail{full};
        while (!tail.empty() && (tail.back() == '\n' || tail.back() == '\r')) {
          tail.remove_suffix(1);
        }
        const std::size_t line_start = tail.rfind('\n');
        const std::string_view status =
            line_start == std::string_view::npos ? tail : tail.substr(line_start + 1);
        if (!status.empty()) {
          emit_line(paint(" \u2717 " +
                              clip(one_line(status), usable_width() > 4 ? usable_width() - 4 : 20),
                          c_error()));
        }
      }
      last_tool_output_ = LastToolOutput{};
      last_tool_output_.valid = true;
      last_tool_output_.is_error = is_error;
      last_tool_output_.text = full;
      const auto details = event.tool_message.find("details");
      if (details != event.tool_message.end() && details->is_object()) {
        const auto wall = details->find("wallTimeSeconds");
        if (wall != details->end() && wall->is_number()) {
          emit_line(paint(" Took " + format_duration(wall->get<double>()), c_dim()));
        }
      }
      ensure_blank_line();
      if (fullscreen_) {
        auto raw = format_indented_lines(preview);
        std::vector<std::string> painted;
        painted.reserve(raw.size());
        for (const auto& line : raw) {
          painted.push_back(paint(line, color));
        }
        last_tool_output_.start_line = tool_stream_start_line_;
        const std::size_t end = fullscreen_lines_.size();
        last_tool_output_.collapsed_lines = painted;
        if (!tools_expanded_) {
          // 流式结束后折叠为预览（与 pi 一致）；完整输出仍保留在 text 中。
          if (last_tool_output_.start_line <= end) {
            std::lock_guard lock(io_);
            fullscreen_lines_.erase(
                fullscreen_lines_.begin() +
                    static_cast<std::ptrdiff_t>(last_tool_output_.start_line),
                fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(end));
            fullscreen_lines_.insert(
                fullscreen_lines_.begin() +
                    static_cast<std::ptrdiff_t>(last_tool_output_.start_line),
                painted.begin(), painted.end());
          }
          last_tool_output_.line_count = painted.size();
          last_tool_output_.expanded = false;
        } else {
          last_tool_output_.line_count =
              end > last_tool_output_.start_line ? end - last_tool_output_.start_line : 0;
          last_tool_output_.expanded = true;
        }
        if (last_tool_output_.line_count > 0) {
          if (tool_blocks_.size() >= 200) {
            tool_blocks_.erase(tool_blocks_.begin());
          }
          tool_blocks_.push_back(last_tool_output_);
          if (tools_expanded_) {
            apply_tool_expansion(true);
          } else {
            render_fullscreen();
          }
        }
      }
      tool_streamed_ = false;
      tool_stream_id_.clear();
      break;
    }

    std::string diff;
    if (event.tool_name == "edit") {
      const auto details = event.tool_message.find("details");
      if (details != event.tool_message.end() && details->is_object()) {
        if (const auto value = details->find("diff");
            value != details->end() && value->is_string()) {
          diff = value->get<std::string>();
        }
      }
    }

    if (!diff.empty()) {
      const std::size_t diff_limit = (!fullscreen_ && tools_expanded_) ? 4000 : 12;
      const auto diff_lines = format_diff_preview(diff, diff_limit);
      last_tool_output_ = LastToolOutput{};
      last_tool_output_.valid = true;
      last_tool_output_.is_diff = true;
      last_tool_output_.text = diff;
      std::vector<std::string> painted;
      painted.reserve(diff_lines.size());
      for (const auto& line : diff_lines) {
        const char* patch_color = line.starts_with("+")    ? c_success()
                                  : line.starts_with("-")  ? c_error()
                                  : line.starts_with("@@") ? c_accent()
                                                           : c_dim();
        painted.push_back(paint(" " + line, patch_color));
      }
      if (fullscreen_) {
        {
          std::lock_guard lock(io_);
          const std::size_t start = fullscreen_lines_.size();
          last_tool_output_.collapsed_lines = painted;
          for (auto& line : painted) {
            fullscreen_lines_.push_back(std::move(line));
          }
          std::size_t erased = 0;
          if (fullscreen_lines_.size() > kMaxTranscriptLines) {
            erased = fullscreen_lines_.size() - kMaxTranscriptLines;
            fullscreen_lines_.erase(fullscreen_lines_.begin(),
                                    fullscreen_lines_.begin() +
                                        static_cast<std::ptrdiff_t>(erased));
          }
          last_tool_output_.start_line = start > erased ? start - erased : 0;
          last_tool_output_.line_count = last_tool_output_.collapsed_lines.size();
        }
        render_fullscreen();
      } else {
        for (const auto& line : painted) {
          emit_line(line);
        }
      }
      if (fullscreen_) {
        if (tool_blocks_.size() >= 200) {
          tool_blocks_.erase(tool_blocks_.begin());
        }
        tool_blocks_.push_back(last_tool_output_);
        if (tools_expanded_) {
          apply_tool_expansion(true);
        }
      }
      ensure_blank_line();
      break;
    }

    last_tool_output_ = LastToolOutput{};
    last_tool_output_.valid = true;
    last_tool_output_.is_error = is_error;
    last_tool_output_.text = full;

    if (fullscreen_) {
      const auto raw = format_indented_lines(preview);
      std::vector<std::string> painted;
      painted.reserve(raw.size());
      for (const auto& line : raw) {
        painted.push_back(paint(line, color));
      }
      {
        std::lock_guard lock(io_);
        const std::size_t start = fullscreen_lines_.size();
        last_tool_output_.collapsed_lines = painted;
        for (auto& line : painted) {
          fullscreen_lines_.push_back(std::move(line));
        }
        std::size_t erased = 0;
        if (fullscreen_lines_.size() > kMaxTranscriptLines) {
          erased = fullscreen_lines_.size() - kMaxTranscriptLines;
          fullscreen_lines_.erase(fullscreen_lines_.begin(),
                                  fullscreen_lines_.begin() + static_cast<std::ptrdiff_t>(erased));
        }
        last_tool_output_.start_line = start > erased ? start - erased : 0;
        last_tool_output_.line_count = last_tool_output_.collapsed_lines.size();
      }
      render_fullscreen();
    } else {
      emit_indented(tools_expanded_ ? full : preview, color);
    }
    if (fullscreen_) {
      if (tool_blocks_.size() >= 200) {
        tool_blocks_.erase(tool_blocks_.begin());
      }
      tool_blocks_.push_back(last_tool_output_);
      if (tools_expanded_) {
        apply_tool_expansion(true);
      }
    }
    ensure_newline();
    const auto details = event.tool_message.find("details");
    if (details != event.tool_message.end() && details->is_object()) {
      const auto wall = details->find("wallTimeSeconds");
      if (wall != details->end() && wall->is_number()) {
        emit_line(paint(" Took " + format_duration(wall->get<double>()), c_dim()));
      }
    }
    ensure_blank_line();
    break;
  }
  case Kind::CompactionStart: {
    ensure_newline();
    emit_line(paint("\u2026 Compacting context (" + event.reason + ")", c_dim()));
    break;
  }
  case Kind::CompactionEnd: {
    ensure_newline();
    if (event.aborted) {
      emit_line(paint("\u25a0 Compaction aborted", c_warning()));
    } else if (!event.error.empty()) {
      const bool nothing_to_do = event.error.find("无需操作") != std::string::npos;
      emit_line(paint(nothing_to_do ? "\u00b7 " + event.error
                                    : "\u2717 Compaction failed: " + event.error,
                      nothing_to_do ? c_dim() : c_error()));
    } else {
      emit_line(paint("\u2713 Context compacted: " + std::to_string(event.tokens_before) +
                          " \u2192 " + std::to_string(event.tokens_after),
                      c_success()));
    }
    break;
  }
  case Kind::AgentEnd: {
    flush_thinking(true);
    emit_text(markdown_.flush());
    markdown_.reset();
    ensure_newline();
    if (event.reason == "aborted") {
      emit_line(paint("\u25a0 Interrupted", c_warning()));
    } else if (event.reason != "completed") {
      emit_line(paint("\u2717 " + event.error, c_error()));
    }
    break;
  }
  default:
    break;
  }
}

int App::run() {
  std::string error;
  if (!terminal_.enable(error)) {
    std::fprintf(stderr, "pith: %s\n", error.c_str());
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
  g_wake_fd = wake_write_;
  g_resize_pending.store(false);
  g_terminate_requested.store(false);
  std::signal(SIGWINCH, on_sigwinch);
  std::signal(SIGTERM, on_terminate);
  std::signal(SIGHUP, on_terminate);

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
    if (g_terminate_requested.load(std::memory_order_relaxed)) {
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
           (steerable_.load(std::memory_order_relaxed) &&
            steering_active_.load(std::memory_order_relaxed)))) {
        draw_footer();
      }
    }

    if (g_resize_pending.exchange(false, std::memory_order_relaxed) &&
        (!running_ || permission_pending_.load(std::memory_order_relaxed) ||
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
    if (!fullscreen_images_.empty()) {
      std::cout << kitty_delete_all_sequence();
      for (auto& image : fullscreen_images_) {
        image.transmitted = false;
      }
    }
    std::cout << "\x1b[?1000l\x1b[?1002l\x1b[?1006l\x1b[?2004l\x1b[?25h\x1b[?1049l" << std::flush;
  }

  g_wake_fd = -1;
  std::signal(SIGWINCH, SIG_DFL);
  std::signal(SIGTERM, SIG_DFL);
  std::signal(SIGHUP, SIG_DFL);
  terminal_.restore();

  return 0;
}

} // namespace pi::tui
