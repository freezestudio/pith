#include "frontend/tui/app.hpp"
#include "base/fs.hpp"
#include "platform/input.hpp"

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
#include "tui/terminal_protocol.hpp"
#include "tui/resume_command.hpp"
#include "base/fs.hpp"
#include "platform/process.hpp"
#include "base/image.hpp"
#include "base/utf8.hpp"
#include "base/version.hpp"


#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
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
struct Rgb {
  int r;
  int g;
  int b;
};

constexpr Rgb kCoralRgb{228, 138, 122};
constexpr Rgb kBlueRgb{79, 142, 179};
constexpr Rgb kYellowRgb{234, 182, 93};

std::string lower_ascii(std::string_view text) {
  std::string out{text};
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

// 与 pi 的 rgbToAnsi256 一致：优先 6×6×6 色立方，灰阶更接近时用灰阶。
int rgb_to_ansi256(Rgb color) {
  static constexpr int kCube[] = {0, 95, 135, 175, 215, 255};
  const auto closest = [](const int* values, int count, int target) {
    int best = 0;
    int best_distance = std::abs(values[0] - target);
    for (int i = 1; i < count; ++i) {
      const int distance = std::abs(values[i] - target);
      if (distance < best_distance) {
        best = i;
        best_distance = distance;
      }
    }
    return best;
  };
  const int ri = closest(kCube, 6, color.r);
  const int gi = closest(kCube, 6, color.g);
  const int bi = closest(kCube, 6, color.b);
  const int cube_index = 16 + 36 * ri + 6 * gi + bi;
  const Rgb cube{kCube[ri], kCube[gi], kCube[bi]};

  const int gray_index = closest(
      [] {
        static constexpr int kGray[] = {8,  18,  28,  38,  48,  58,  68,  78,
                                        88, 98,  108, 118, 128, 138, 148, 158,
                                        168, 178, 188, 198, 208, 218, 228, 238};
        return kGray;
      }(),
      24,
      static_cast<int>(std::lround(0.299 * color.r + 0.587 * color.g + 0.114 * color.b)));
  const Rgb gray{8 + gray_index * 10, 8 + gray_index * 10, 8 + gray_index * 10};
  const auto distance = [](Rgb a, Rgb b) {
    const double dr = a.r - b.r;
    const double dg = a.g - b.g;
    const double db = a.b - b.b;
    return dr * dr * 0.299 + dg * dg * 0.587 + db * db * 0.114;
  };
  const int spread = std::max({color.r, color.g, color.b}) - std::min({color.r, color.g, color.b});
  if (spread < 10 && distance(color, gray) < distance(color, cube)) {
    return 232 + gray_index;
  }
  return cube_index;
}

std::string ansi_color(Rgb color, bool background, bool truecolor) {
  const int prefix = background ? 48 : 38;
  if (truecolor) {
    return "\x1b[" + std::to_string(prefix) + ";2;" + std::to_string(color.r) + ";" +
           std::to_string(color.g) + ";" + std::to_string(color.b) + "m";
  }
  return "\x1b[" + std::to_string(prefix) + ";5;" + std::to_string(rgb_to_ansi256(color)) +
         "m";
}

// 与 pi 的终端能力检测保持一致：未知终端保守使用 256 色。
bool terminal_truecolor() {
  if (const char* override = std::getenv("PI_TRUE_COLOR");
      override != nullptr && *override != '\0') {
    if (std::strcmp(override, "1") == 0) {
      return true;
    }
    if (std::strcmp(override, "0") == 0) {
      return false;
    }
  }
  const std::string color_term =
      lower_ascii(std::getenv("COLORTERM") == nullptr ? "" : std::getenv("COLORTERM"));
  if (color_term == "truecolor" || color_term == "24bit") {
    return true;
  }
  const std::string term =
      lower_ascii(std::getenv("TERM") == nullptr ? "" : std::getenv("TERM"));
  if (term.ends_with("-direct")) {
    return true;
  }
  const std::string program =
      lower_ascii(std::getenv("TERM_PROGRAM") == nullptr ? "" : std::getenv("TERM_PROGRAM"));
  if (program == "ghostty" || program == "kitty" || program == "wezterm" ||
      program == "iterm.app" || program == "vscode" || program == "zed" ||
      program == "alacritty" || program == "warpterminal" || program == "rex") {
    return true;
  }
  return std::getenv("KITTY_WINDOW_ID") != nullptr ||
         std::getenv("WEZTERM_PANE") != nullptr ||
         std::getenv("ITERM_SESSION_ID") != nullptr ||
         std::getenv("WT_SESSION") != nullptr ||
         std::getenv("ALACRITTY_WINDOW_ID") != nullptr ||
         std::getenv("GHOSTTY_RESOURCES_DIR") != nullptr ||
         std::getenv("WARP_SESSION_ID") != nullptr;
}

struct LogoPalette {
  bool enabled = false;
  std::string coral;
  std::string blue;
  std::string yellow;
  std::string blue_bg;
  std::string reset = "\x1b[0m";
};

LogoPalette make_logo_palette(bool color, bool truecolor) {
  LogoPalette palette;
  if (!color) {
    return palette;
  }
  palette.enabled = true;
  palette.coral = ansi_color(kCoralRgb, false, truecolor);
  palette.blue = ansi_color(kBlueRgb, false, truecolor);
  palette.yellow = ansi_color(kYellowRgb, false, truecolor);
  palette.blue_bg = ansi_color(kBlueRgb, true, truecolor);
  return palette;
}

// pi 原始 logo 的两行（4 格宽）。
std::string pi_logo_top(const LogoPalette& palette) {
  if (!palette.enabled) {
    return "\u2580\u2580\u2588 ";
  }
  return palette.coral + palette.blue_bg + "\u2580" + palette.reset + palette.coral +
         "\u2580\u2588" + palette.reset + " ";
}

std::string pi_logo_bottom(const LogoPalette& palette) {
  if (!palette.enabled) {
    return "\u2588\u2580 \u2588";
  }
  return palette.blue + "\u2588\u2580" + palette.reset + " " + palette.yellow + "\u2588" +
         palette.reset;
}

// “t”：上横线 + 竖干，底部带短脚（4×4 像素）。
std::string t_top(const LogoPalette& palette) {
  if (!palette.enabled) {
    return "\u2584\u2588\u2584";
  }
  return palette.coral + "\u2584\u2588\u2584" + palette.reset;
}

std::string t_bottom(const LogoPalette& palette) {
  if (!palette.enabled) {
    return " \u2588\u2584";
  }
  return " " + palette.coral + "\u2588\u2584" + palette.reset;
}

// “h”：左竖干 + 肩部 + 右竖干（4×4 像素）。
std::string h_top(const LogoPalette& palette) {
  if (!palette.enabled) {
    return "\u2588\u2584\u2584";
  }
  return palette.blue + "\u2588\u2584\u2584" + palette.reset;
}

std::string h_bottom(const LogoPalette& palette) {
  if (!palette.enabled) {
    return "\u2588 \u2588";
  }
  return palette.blue + "\u2588 \u2588" + palette.reset;
}

std::string pith_logo_top(const LogoPalette& palette) {
  // 与 pi 一样保留 1 格左边距；t/h 直接相接，不留字间距。
  return " " + pi_logo_top(palette) + t_top(palette) + h_top(palette) + " ";
}

std::string pith_logo_bottom(const LogoPalette& palette) {
  return " " + pi_logo_bottom(palette) + t_bottom(palette) + h_bottom(palette) + " ";
}

// Apple Terminal 对半块字符的行间对齐有间隙，退回文字标识。
bool supports_pixel_logo() {
  const char* program = std::getenv("TERM_PROGRAM");
  return program == nullptr || std::strcmp(program, "Apple_Terminal") != 0;
}

std::string pith_wordmark(const LogoPalette& palette) {
  if (!palette.enabled) {
    return "pith";
  }
  return palette.coral + "p" + palette.reset + palette.yellow + "i" + palette.reset +
         palette.blue + "t" + palette.reset + palette.coral + "h" + palette.reset;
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
    for (const auto& binding : runtime_.plugins->keybindings()) {
      const std::string key = Keybindings::parse_binding(binding.key);
      if (!key.empty()) {
        keybindings_.bind("plugin." + binding.command, key);
      }
    }
  }
  loop_.set_cache_warming_observer([this](const context::CacheWarmingOutcome& outcome) {
    if (!runtime_.settings.notices.cache_warming || !outcome.warmed ||
        outcome.usage.cost <= 0.0) {
      return;
    }
    char text[96];
    std::snprintf(text, sizeof(text), "\u00b7 cache warming cost $%.4f", outcome.usage.cost);
    emit_line(paint(text, c_dim()));
  });
  resume_token_ = tui::resume_token();
  program_status_ = tui::program_status_enabled();
}

App::~App() {
  loop_.set_cache_warming_observer({});
  if (tui_stats_ && frame_count_ > 0) {
    std::fprintf(stderr,
                 "pith tui stats: frames=%zu last=%.2fms avg=%.2fms max=%.2fms slow=%zu\n",
                 frame_count_, frame_last_ms_, frame_total_ms_ / static_cast<double>(frame_count_),
                 frame_max_ms_, frame_slow_);
  }
  if (runtime_.plugins) {
    runtime_.plugins->set_ui_handler({});
  }
  wakeup_.reset();
  input_wait_.reset();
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
  if (wakeup_) {
    wakeup_->signal();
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
      emit_line(paint("  " + clip_display(pi::fs::to_utf8(path), content_width), c_dim()));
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
  const LogoPalette palette = make_logo_palette(color_, terminal_truecolor());
  std::string header = pixel_logo ? pith_logo_top(palette) : pith_wordmark(palette);
  header += paint(" v" PITH_VERSION "  \u00b7  ", c_dim()) +
            paint(runtime_.model.provider + "/" + model_, c_dim()) +
            paint("  \u00b7  ", c_dim()) + pi::fs::to_utf8(cwd_);
  const std::string name = session_.session_name();
  if (!name.empty()) {
    header += paint("  \u00b7  ", c_dim()) + name;
  }
  emit_line(header);
  // logo 含边距共 12 格（回退 wordmark 为 4 格）；提示行与版本列对齐。
  if (pixel_logo) {
    emit_line(pith_logo_bottom(palette) + " " + paint(hints, c_dim()));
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

void App::write_terminal(std::string_view sequence) {
  if (sequence.empty()) {
    return;
  }
  std::lock_guard lock(io_);
  std::cout << sequence << std::flush;
}

void App::report_status(std::string state, std::string kind, std::string message) {
  if (!program_status_) {
    return;
  }
  if (message.empty()) {
    message = session_.session_name();
  }
  const std::string sequence = tui::osc_status({std::move(state), std::move(kind),
                                                std::move(message), "pith"});
  std::lock_guard lock(io_);
  if (sequence.empty() || sequence == last_status_sequence_) {
    return;
  }
  last_status_sequence_ = sequence;
  std::cout << sequence << std::flush;
}

void App::update_resume_command() {
  if (!resume_token_) {
    return;
  }
  const int pid = pi::platform::process_id();
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  if (session_.message_count() == 0) {
    write_terminal(tui::osc_resume_clear(*resume_token_, pid, now));
    return;
  }
  const std::vector<std::string> argv =
      tui::build_resume_argv(runtime_.options, session_.header().id, runtime_.session_path);
  const std::string cwd = pi::fs::to_utf8(runtime_.cwd);
  const std::string sequence = tui::osc_resume(*resume_token_, pid, now, argv, cwd);
  if (sequence.empty() || sequence.size() > 2048) {
    write_terminal(tui::osc_resume_clear(*resume_token_, pid, now));
    return;
  }
  write_terminal(sequence);
}

void App::clear_terminal_records() {
  const int pid = pi::platform::process_id();
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  if (resume_token_) {
    write_terminal(tui::osc_resume_clear(*resume_token_, pid, now));
  }
  if (program_status_) {
    write_terminal(tui::osc_status_clear());
  }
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
