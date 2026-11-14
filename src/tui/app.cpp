#include "tui/app.hpp"

#include "cli/paths.hpp"
#include "util/utf8.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pi::tui {

namespace {

constexpr std::string_view kPrompt = "\x1b[36m\u203a \x1b[0m";
constexpr std::size_t kPromptWidth = 2;

const char* kDim = "\x1b[2m";
const char* kCyan = "\x1b[36m";
const char* kGreen = "\x1b[32m";
const char* kRed = "\x1b[31m";
const char* kYellow = "\x1b[33m";
const char* kMagenta = "\x1b[35m";
const char* kReset = "\x1b[0m";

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

std::string one_line(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    out.push_back(c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
  }
  return out;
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

// 工具结果预览：最多 3 行，每行 160 字符。
std::string tool_preview(const agent::Json& message) {
  const std::string text = message_text(message);
  std::string out;
  std::size_t start = 0;
  int lines = 0;
  while (start <= text.size() && lines < 3) {
    const std::size_t end = text.find('\n', start);
    const std::size_t stop = end == std::string::npos ? text.size() : end;
    std::string line = clip(one_line(std::string_view{text}.substr(start, stop - start)), 160);
    if (!line.empty()) {
      if (!out.empty()) {
        out.push_back('\n');
      }
      out += line;
      ++lines;
    }
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  if (out.empty()) {
    return "(no output)";
  }
  const std::size_t newlines = static_cast<std::size_t>(std::count(out.begin(), out.end(), '\n'));
  if (text.size() > out.size() && newlines >= 2) {
    out += "\n\u2026";
  }
  return out;
}

} // namespace

App::App(agent::AgentLoop& loop, session::Session& session, cli::Runtime& runtime,
         context::Resources resources, std::string model, std::filesystem::path cwd)
    : loop_(loop), session_(session), runtime_(runtime), resources_(std::move(resources)),
      model_(std::move(model)), cwd_(std::move(cwd)) {
  color_ = std::getenv("NO_COLOR") == nullptr;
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

void App::wake_main() const {
  if (wake_write_ >= 0) {
    const char byte = 1;
    const ssize_t ignored = ::write(wake_write_, &byte, 1);
    (void)ignored;
  }
}

void App::print_banner() {
  std::lock_guard lock(io_);
  std::cout << paint("pi_cpp", kCyan) << paint("  \u00b7  ", kDim) << model_
            << paint("  \u00b7  ", kDim) << cwd_.native() << '\n';
  std::cout << paint("Ctrl-C 中止  \u00b7  Ctrl-D 退出  \u00b7  /exit 退出  \u00b7  /compact "
                     "压缩上下文  \u00b7  /session 状态",
                     kDim)
            << '\n';
  std::cout.flush();
  at_line_start_ = true;
}

void App::redraw_prompt() {
  std::lock_guard lock(io_);

  const std::size_t width = terminal_width();
  const std::size_t available = width > kPromptWidth ? width - kPromptWidth : 1;

  const std::string& text = editor_.text();
  const std::size_t cursor = editor_.cursor();

  // 水平滚动：保证光标在可视窗口内。
  std::size_t start = 0;
  while (start < cursor && pi::utf8::display_width(
                               std::string_view{text}.substr(start, cursor - start)) >= available) {
    start = pi::utf8::next_codepoint(text, start);
  }

  std::size_t end = start;
  std::size_t used = 0;
  while (end < text.size()) {
    const auto decoded = pi::utf8::decode(text, end);
    const std::size_t cell = static_cast<std::size_t>(pi::utf8::codepoint_width(decoded.codepoint));
    if (used + cell > available) {
      break;
    }
    used += cell;
    end += decoded.length;
  }

  std::cout << "\r\x1b[2K" << kPrompt << std::string_view{text}.substr(start, end - start);
  const std::size_t cursor_prefix =
      pi::utf8::display_width(std::string_view{text}.substr(start, cursor - start));
  const std::size_t tail = used > cursor_prefix ? used - cursor_prefix : 0;
  if (tail > 0) {
    std::cout << "\x1b[" << tail << 'D';
  }
  std::cout.flush();
  at_line_start_ = false;
}

void App::ensure_newline() {
  std::lock_guard lock(io_);
  if (!at_line_start_) {
    std::cout << '\n';
    at_line_start_ = true;
  }
}

void App::emit_text(std::string_view text) {
  if (text.empty()) {
    return;
  }
  std::lock_guard lock(io_);
  std::cout << text;
  std::cout.flush();
  at_line_start_ = text.back() == '\n';
}

void App::emit_line(const std::string& text) {
  std::lock_guard lock(io_);
  std::cout << text << '\n';
  std::cout.flush();
  at_line_start_ = true;
}

void App::notify_abort() {
  std::lock_guard lock(io_);
  if (abort_notified_) {
    return;
  }
  abort_notified_ = true;
  if (!at_line_start_) {
    std::cout << '\n';
  }
  std::cout << paint("正在中止\u2026", kYellow) << '\n';
  std::cout.flush();
  at_line_start_ = true;
}

void App::handle_idle_key(const Key& key) {
  using Kind = Key::Kind;
  bool redraw = true;

  switch (key.kind) {
  case Kind::Char:
    editor_.insert(key.text);
    break;
  case Kind::Enter:
    submit();
    return;
  case Kind::Backspace:
    editor_.backspace();
    break;
  case Kind::Delete:
    editor_.delete_forward();
    break;
  case Kind::Left:
    editor_.move_left();
    break;
  case Kind::Right:
    editor_.move_right();
    break;
  case Kind::Up:
    redraw = editor_.history_prev();
    break;
  case Kind::Down:
    redraw = editor_.history_next();
    break;
  case Kind::Home:
    editor_.move_home();
    break;
  case Kind::End:
    editor_.move_end();
    break;
  case Kind::CtrlA:
    editor_.move_home();
    break;
  case Kind::CtrlE:
    editor_.move_end();
    break;
  case Kind::CtrlB:
    editor_.move_left();
    break;
  case Kind::CtrlF:
    editor_.move_right();
    break;
  case Kind::CtrlK:
    editor_.delete_to_end();
    break;
  case Kind::CtrlU:
    editor_.delete_to_start();
    break;
  case Kind::CtrlW:
    editor_.delete_word_backward();
    break;
  case Kind::CtrlP:
    redraw = editor_.history_prev();
    break;
  case Kind::CtrlN:
    redraw = editor_.history_next();
    break;
  case Kind::CtrlC:
    editor_.clear();
    break;
  case Kind::CtrlD:
    if (editor_.empty()) {
      quit_ = true;
      return;
    }
    editor_.delete_forward();
    break;
  default:
    redraw = false;
    break;
  }

  if (redraw) {
    redraw_prompt();
  }
}

void App::handle_key(const Key& key) {
  if (running_) {
    if (key.kind == Key::Kind::CtrlC) {
      loop_.abort();
      notify_abort();
    }
    return;
  }
  handle_idle_key(key);
}

void App::submit() {
  if (editor_.empty()) {
    return;
  }
  std::string text = editor_.take();
  if (text == "/exit" || text == "/quit") {
    quit_ = true;
    return;
  }

  {
    std::lock_guard lock(io_);
    std::cout << "\r\x1b[2K" << paint("\u203a ", kCyan) << text << '\n';
    std::cout.flush();
    at_line_start_ = true;
  }

  if (text == "/session") {
    const std::int64_t tokens = loop_.estimated_context_tokens();
    const std::int64_t window = loop_.options().compaction.context_window;
    const int percent = window > 0 ? static_cast<int>(tokens * 100 / window) : 0;
    emit_line(paint(
        "messages=" + std::to_string(session_.message_count()) + "  \u00b7  context\u2248" +
            std::to_string(tokens) + "/" + std::to_string(window) + " (" + std::to_string(percent) +
            "%)  \u00b7  auto-compact=" + (loop_.options().compaction.enabled ? "on" : "off"),
        kDim));
    redraw_prompt();
    return;
  }

  if (text == "/tree") {
    const auto& entries = session_.entries();
    std::unordered_map<std::string, std::size_t> index;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      index.emplace(std::string{entries[i].id()}, i);
    }
    emit_line(paint("会话树（* = 当前叶子）", kDim));
    std::size_t shown = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (shown++ >= 100) {
        emit_line(paint("\u2026 仅显示前 100 条", kDim));
        break;
      }
      const auto& entry = entries[i];
      std::size_t depth = 0;
      auto parent = entry.parent_id();
      while (parent && index.contains(std::string{*parent}) && depth < 32) {
        ++depth;
        parent = entries[index[std::string{*parent}]].parent_id();
      }
      std::string preview;
      if (entry.is_message()) {
        preview = entry.message().role().empty() ? "" : std::string{entry.message().role()};
        const std::string message_text = entry.message().text();
        if (!message_text.empty()) {
          preview += "  " + clip(one_line(message_text), 60);
        }
      }
      const bool active = i + 1 == entries.size();
      emit_line(paint(std::string(active ? "* " : "  ") + std::string(depth * 2, ' ') +
                          std::string{entry.id()} + "  " + std::string{entry.type()} + "  " +
                          preview,
                      active ? kCyan : kDim));
    }
    redraw_prompt();
    return;
  }

  if (text == "/sessions") {
    const auto session_dir = runtime_.options.session_dir.empty() ? cli::default_session_dir()
                                                                  : runtime_.options.session_dir;
    const auto sessions = cli::list_sessions(session_dir, runtime_.cwd);
    emit_line(paint("当前目录会话（* = 当前）", kDim));
    std::size_t shown = 0;
    for (auto it = sessions.rbegin(); it != sessions.rend() && shown < 20; ++it, ++shown) {
      const bool current = *it == runtime_.session_path;
      emit_line(paint(std::string{current ? "* " : "  "} + it->filename().native(),
                      current ? kCyan : kDim));
    }
    emit_line(paint("使用 --session <id> 或 --fork <id> 打开/复制会话", kDim));
    redraw_prompt();
    return;
  }

  if (text == "/model" || text.rfind("/model ", 0) == 0) {
    if (text.size() <= 6) {
      emit_line(paint("当前模型: " + runtime_.model.provider + "/" + runtime_.model.id, kDim));
      std::size_t shown = 0;
      for (const auto* candidate : runtime_.registry.search("")) {
        if (shown++ >= 20) {
          emit_line(paint("\u2026 使用 /model <pattern> 搜索更多模型", kDim));
          break;
        }
        const bool current =
            candidate->provider == runtime_.model.provider && candidate->id == runtime_.model.id;
        emit_line(paint(std::string{current ? "* " : "  "} + candidate->provider + "/" +
                            candidate->id + "  " +
                            pi::provider::format_token_count(candidate->context_window),
                        current ? kCyan : kDim));
      }
    } else {
      std::string pattern = text.substr(7);
      while (!pattern.empty() && pattern.front() == ' ') {
        pattern.erase(pattern.begin());
      }
      pi::provider::ModelInfo selected;
      std::string error;
      if (runtime_.switch_model(pattern, "", loop_.options(), selected, error)) {
        model_ = selected.id;
        emit_line(paint("\u2713 model \u2192 " + selected.provider + "/" + selected.id, kGreen));
      } else {
        emit_line(paint("\u2717 " + error, kRed));
      }
    }
    redraw_prompt();
    return;
  }

  if (text == "/compact" || text.rfind("/compact ", 0) == 0) {
    std::string instructions;
    if (text.size() > 9) {
      instructions = text.substr(9);
    }
    const auto outcome = loop_.compact(
        instructions, [this](const agent::AgentEvent& event) { render_event(event); });
    (void)outcome;
    redraw_prompt();
    return;
  }

  if (auto expanded = context::expand_input(text, resources_)) {
    text = std::move(*expanded);
  }

  running_ = true;
  abort_notified_ = false;
  if (worker_.joinable()) {
    worker_.join();
  }
  worker_ = std::thread([this, text] { run_agent(text); });
}

void App::run_agent(std::string text) {
  loop_.run(std::move(text), [this](const agent::AgentEvent& event) { render_event(event); });

  running_ = false;
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();
}

void App::render_event(const agent::AgentEvent& event) {
  using Kind = agent::AgentEvent::Kind;

  switch (event.kind) {
  case Kind::MessageDelta:
    if (event.channel == "text") {
      emit_text(event.text);
    }
    break;
  case Kind::MessageEnd:
    if (event.message.value("role", "") == "assistant") {
      ensure_newline();
    }
    break;
  case Kind::ToolStart: {
    ensure_newline();
    std::string args = event.tool_arguments.dump();
    args = clip(one_line(args), 120);
    emit_line(paint("\u23fa ", kMagenta) + paint(event.tool_name, kCyan) + " " + paint(args, kDim));
    break;
  }
  case Kind::ToolEnd: {
    ensure_newline();
    const bool is_error = event.tool_message.value("isError", false);
    const std::string preview = tool_preview(event.tool_message);
    const char* color = is_error ? kRed : kDim;
    std::string block;
    std::size_t start = 0;
    int line = 0;
    while (start <= preview.size()) {
      const std::size_t end = preview.find('\n', start);
      const std::size_t stop = end == std::string::npos ? preview.size() : end;
      if (line != 0) {
        block.push_back('\n');
      }
      block += paint("  \u23bf ", color);
      block += paint(std::string_view{preview}.substr(start, stop - start), color);
      ++line;
      if (end == std::string::npos) {
        break;
      }
      start = end + 1;
    }
    emit_line(block);
    break;
  }
  case Kind::CompactionStart: {
    ensure_newline();
    emit_line(
        paint("\u2026 \u6b63\u5728\u538b\u7f29\u4e0a\u4e0b\u6587 (" + event.reason + ")", kDim));
    break;
  }
  case Kind::CompactionEnd: {
    ensure_newline();
    if (event.aborted) {
      emit_line(paint("\u25a0 \u538b\u7f29\u5df2\u4e2d\u6b62", kYellow));
    } else if (!event.error.empty()) {
      const bool nothing_to_do = event.error.find("无需操作") != std::string::npos;
      emit_line(paint(nothing_to_do ? "\u00b7 " + event.error
                                    : "\u2717 \u538b\u7f29\u5931\u8d25: " + event.error,
                      nothing_to_do ? kDim : kRed));
    } else {
      emit_line(paint(
          "\u2713 \u4e0a\u4e0b\u6587\u5df2\u538b\u7f29: " + std::to_string(event.tokens_before) +
              " \u2192 " + std::to_string(event.tokens_after),
          kGreen));
    }
    break;
  }
  case Kind::AgentEnd: {
    ensure_newline();
    if (event.reason == "completed") {
      emit_line(paint("\u2713 \u5b8c\u6210", kGreen));
    } else if (event.reason == "aborted") {
      emit_line(paint("\u25a0 \u5df2\u4e2d\u6b62", kYellow));
    } else {
      emit_line(paint("\u2717 " + event.error, kRed));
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
    std::fprintf(stderr, "pi: %s\n", error.c_str());
    return 1;
  }

  int pipe_fds[2] = {-1, -1};
  if (::pipe(pipe_fds) != 0) {
    std::fprintf(stderr, "pi: 创建唤醒管道失败: %s\n", std::strerror(errno));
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

  print_banner();
  redraw_prompt();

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

    const int ready = ::poll(fds, 2, -1);
    if (ready < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }

    if ((fds[1].revents & POLLIN) != 0) {
      char buffer[64];
      while (::read(wake_read_, buffer, sizeof(buffer)) > 0) {
      }
      if (prompt_dirty_.exchange(false, std::memory_order_relaxed) && !running_) {
        redraw_prompt();
      }
    }

    if (g_resize_pending.exchange(false, std::memory_order_relaxed) && !running_) {
      redraw_prompt();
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

  g_wake_fd = -1;
  std::signal(SIGWINCH, SIG_DFL);
  std::signal(SIGTERM, SIG_DFL);
  std::signal(SIGHUP, SIG_DFL);
  terminal_.restore();

  if (!at_line_start_) {
    std::cout << '\n';
    std::cout.flush();
  }
  return 0;
}

} // namespace pi::tui
