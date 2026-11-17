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

namespace {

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
  pickers_.completion = CompletionState{};
  transcript_.scroll_offset() = 0;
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
  const std::size_t prompt_line = fullscreen_ ? transcript_.lines().size() : 0;
  emit_line(echoed);
  if (fullscreen_) {
    transcript_.prompt_lines().push_back(prompt_line);
    if (transcript_.prompt_lines().size() > 500) {
      transcript_.prompt_lines().erase(transcript_.prompt_lines().begin(),
                          transcript_.prompt_lines().begin() + static_cast<std::ptrdiff_t>(transcript_.prompt_lines().size() - 500));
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
      block.id = transcript_.next_image_id()++;
      block.base64 = data;
      {
        std::lock_guard lock(io_);
        block.start_line = transcript_.lines().size();
        for (std::size_t row = 0; row < block.height; ++row) {
          transcript_.lines().emplace_back();
        }
      }
      transcript_.images().push_back(std::move(block));
    }
    render_fullscreen();
  }
  ensure_blank_line();

  if (handle_slash_command(command)) {
    command_handled = true;
    return;
  }

  auto expanded = context::expand_input(text, resources_);
  if (!expanded) {
    emit_line(paint("\u2717 " + expanded.error().message, c_error()));
    editor_.set_text(text, text.size());
    command_handled = true;
    return;
  }
  if (*expanded) {
    text = std::move(**expanded);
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
    if (!transcript_.images().empty()) {
      std::cout << kitty_delete_all_sequence();
      for (auto& image : transcript_.images()) {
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
