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
#include "base/version.hpp"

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

// pith 图形 mark：左侧复用 pi 的 4×2 半块 “Pi”，右侧追加同风格的
// “t”“h”，整体视觉读作 “Pith”。品牌色固定（珊瑚/蓝/黄）。
constexpr const char* kCoral = "\x1b[38;2;228;138;122m";
constexpr const char* kYellow = "\x1b[38;2;234;182;93m";
constexpr const char* kBlue = "\x1b[38;2;79;142;179m";
constexpr const char* kBlueBg = "\x1b[48;2;79;142;179m";
constexpr const char* kLogoReset = "\x1b[0m";

// pi 原始 logo 的两行（4 格宽）。
std::string pi_logo_top(bool color) {
  if (!color) {
    return "\u2580\u2580\u2588 ";
  }
  return std::string{kCoral} + kBlueBg + "\u2580" + kLogoReset + kCoral + "\u2580\u2588" +
         kLogoReset + " ";
}

std::string pi_logo_bottom(bool color) {
  if (!color) {
    return "\u2588\u2580 \u2588";
  }
  return std::string{kBlue} + "\u2588\u2580" + kLogoReset + " " + kYellow + "\u2588" +
         kLogoReset;
}

// “t”：上横线 + 竖干，底部右侧带短脚（4×4 像素）。
std::string t_top(bool color) {
  if (!color) {
    return "\u2584\u2588\u2584 ";
  }
  return std::string{kCoral} + "\u2584\u2588\u2584" + kLogoReset + " ";
}

std::string t_bottom(bool color) {
  if (!color) {
    return " \u2588\u2584 ";
  }
  return std::string{" "} + kCoral + "\u2588\u2584" + kLogoReset + " ";
}

// “h”：左竖干 + 肩部 + 右竖干（4×4 像素）。
std::string h_top(bool color) {
  if (!color) {
    return "\u2588\u2584\u2584";
  }
  return std::string{kBlue} + "\u2588\u2584\u2584" + kLogoReset;
}

std::string h_bottom(bool color) {
  if (!color) {
    return "\u2588 \u2588";
  }
  return std::string{kBlue} + "\u2588 \u2588" + kLogoReset;
}

std::string pith_logo_top(bool color) {
  // 与 pi 一样保留 1 格左边距；各字形之间统一 1 格间距。
  return " " + pi_logo_top(color) + t_top(color) + h_top(color) + " ";
}

std::string pith_logo_bottom(bool color) {
  return " " + pi_logo_bottom(color) + t_bottom(color) + h_bottom(color) + " ";
}

// Apple Terminal 对半块字符的行间对齐有间隙，退回文字标识。
bool supports_pixel_logo() {
  const char* program = std::getenv("TERM_PROGRAM");
  return program == nullptr || std::strcmp(program, "Apple_Terminal") != 0;
}

std::string pith_wordmark(bool color) {
  if (!color) {
    return "pith";
  }
  return std::string{kCoral} + "p" + kLogoReset + kYellow + "i" + kLogoReset + kBlue + "t" +
         kLogoReset + kCoral + "h" + kLogoReset;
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
  git_branch_ = detect_git_branch(cwd_);
  if (const char* stats = std::getenv("PITH_TUI_STATS");
      stats != nullptr && *stats != '\0' && *stats != '0') {
    tui_stats_ = true;
  }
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
  if (runtime_.plugins) {
    runtime_.plugins->set_ui_handler([this](const provider::Json& request) {
      return handle_plugin_ui_request(request);
    });
  }
}

App::~App() {
  if (tui_stats_ && frame_count_ > 0) {
    std::fprintf(stderr,
                 "pith tui stats: frames=%zu last=%.2fms avg=%.2fms max=%.2fms slow=%zu\n",
                 frame_count_, frame_last_ms_, frame_total_ms_ / static_cast<double>(frame_count_),
                 frame_max_ms_, frame_slow_);
  }
  if (runtime_.plugins) {
    runtime_.plugins->set_ui_handler({});
  }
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
  info.git_branch = git_branch_;
  return info;
}

std::string App::status_line() const {
  return format_status_line(status_info(), usable_width(), theme_.warning, theme_.error);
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
  const std::string hints =
      "Esc 中止  \u00b7  Ctrl-C 清空  \u00b7  Ctrl-D 退出  \u00b7  / 命令  \u00b7  "
      "@ 文件  \u00b7  ! bash";
  const bool pixel_logo = supports_pixel_logo();
  std::string header = pixel_logo ? pith_logo_top(color_) : pith_wordmark(color_);
  header += paint(" v" PITH_VERSION "  \u00b7  ", c_dim()) +
            paint(runtime_.model.provider + "/" + model_, c_dim()) +
            paint("  \u00b7  ", c_dim()) + cwd_.native();
  const std::string name = session_.session_name();
  if (!name.empty()) {
    header += paint("  \u00b7  ", c_dim()) + name;
  }
  emit_line(header);
  // logo 含边距共 13 格（回退 wordmark 为 4 格）；提示行与版本列对齐。
  if (pixel_logo) {
    emit_line(pith_logo_bottom(color_) + " " + paint(hints, c_dim()));
  } else {
    emit_line("     " + paint(hints, c_dim()));
  }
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

} // namespace pi::tui
