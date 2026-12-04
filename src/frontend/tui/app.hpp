#pragma once

// TUI 编排：多行编辑器 + 原生 pi 风格底部状态栏。
// regular 模式写终端 scrollback；fullscreen 模式使用 alt-screen 与整帧渲染。

#include "agent/loop.hpp"
#include "runtime/runtime.hpp"
#include "context/resources.hpp"
#include "session/store.hpp"
#include "tui/completion.hpp"
#include "tui/cache_notice.hpp"
#include "tui/format.hpp"
#include "tui/key_parser.hpp"
#include "tui/keybindings.hpp"
#include "tui/line_editor.hpp"
#include "tui/markdown.hpp"
#include "tui/search.hpp"
#include "tui/terminal.hpp"
#include "tui/theme.hpp"
#include "tui/pickers.hpp"
#include "tui/plugin_ui.hpp"
#include "tui/transcript_model.hpp"
#include "tui/tool_view.hpp"
#include "tui/view_state.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pi::platform {
class InputWait;
class WakeupPipe;
}

namespace pi::tui {

class App {
public:
  enum class SessionAction { None, Resume, New, Fork, Reload, Import };
  struct SessionRequest {
    SessionAction action = SessionAction::None;
    std::filesystem::path path;
  };

  App(agent::AgentLoop& loop, session::Session& session, runtime::Runtime& runtime,
      context::Resources resources, std::string model, std::filesystem::path cwd,
      std::string initial_prompt = {}, bool open_resume_picker = false, bool show_startup = true,
      std::string session_note = {}, bool fullscreen = false,
      std::vector<provider::Json> initial_images = {}, Theme theme = builtin_theme("dark"),
      Keybindings keybindings = Keybindings{});
  ~App();

  App(const App&) = delete;
  App& operator=(const App&) = delete;

  int run();
  // /resume /new /fork 请求由 tui::run 重新装配 runtime。
  [[nodiscard]] SessionRequest take_session_request();

private:
  void print_startup();
  void print_resources();
  void draw_footer();
  void erase_footer_locked();
  void submit();
  // 处理 /command 与 !bash；返回 true 表示已消费输入。
  bool handle_slash_command(const std::string& command);
  void handle_key(const Key& key);
  void handle_idle_key(const Key& key);
  void handle_trust_key(const Key& key);
  // 运行中编辑输入框并把 Enter 作为 steering 发送给 agent。
  void handle_steering_key(const Key& key);
  void submit_steering();
  void submit_follow_up();
  // 把 steer/follow-up 队列合并回编辑器；返回条数。
  std::size_t restore_queue_to_editor();
  void dequeue_queued();
  void handle_ctrl_c();
  void apply_thinking_level(const std::string& level);
  void cycle_thinking(int delta);
  void toggle_thinking();
  void suspend();
  // Kitty keyboard protocol + xterm modifyOtherKeys。
  void enable_keyboard_protocol(bool enable);
  void request_footer_redraw();
  void flush_thinking(bool force);
  // 权限确认：worker 阻塞等待主线程按键。
  bool confirm_tool_call(const std::string& tool, const provider::Json& args,
                         const std::string& reason, const std::atomic_bool* abort);
  void handle_permission_key(const Key& key);
  void handle_plugin_ui_key(const Key& key);
  // transcript 搜索（fullscreen）。
  void open_search(std::string initial);
  void close_search();
  void update_search();
  void move_search(int delta);
  void jump_to_search();
  void handle_search_key(const Key& key);
  void handle_mouse(const MouseEvent& event);
  void copy_selection();
  [[nodiscard]] std::string selected_text() const;
  void open_external_editor();
  void copy_last_message();
  void paste_clipboard();
  bool handle_dropped_paths(std::string_view text);
  void toggle_tool_output();

  void refresh_completion();
  void move_completion(int delta);
  bool apply_selected_completion();
  void open_model_picker();
  void move_model_picker(int delta);
  void apply_model_picker();
  void cycle_model(int delta);
  void open_session_picker();
  void move_session_picker(int delta);
  void apply_session_picker();
  void open_tree_picker();
  void move_tree_picker(int delta);
  void apply_tree_picker(bool summarize);
  void run_branch_switch(std::string target_id, bool summarize);

  void render_event(const agent::AgentEvent& event);
  void run_agent(std::string text, std::vector<provider::Json> images);
  void run_shell(std::string command, bool include_context);
  void notify_plugins(std::string_view event, const provider::Json& payload);
  // 拦截 session_before_*：返回 nullopt 表示被插件取消（已提示原因）。
  [[nodiscard]] std::optional<provider::Json>
  intercept_plugin_event(std::string_view event, const provider::Json& payload);
  // 插件 UI 请求：当前支持 confirm；select/input 返回错误。
  [[nodiscard]] Result<provider::Json> handle_plugin_ui_request(const provider::Json& request);

  void emit_text(std::string_view text);
  void emit_indented(std::string_view text, const char* color);
  void emit_line(const std::string& text);
  // 直接写终端的 OSC 序列（7501/7577），不进入 transcript。
  void write_terminal(std::string_view sequence);
  void report_status(std::string state, std::string kind = {}, std::string message = {});
  void update_resume_command();
  // 用户主动退出：移除终端里的 resume/status 记录。
  void clear_terminal_records();
  void ensure_newline();
  void ensure_blank_line();
  void notify_abort();
  void show_working();
  void clear_working_locked();
  void wake_main() const;

  void append_fullscreen(std::string_view text);
  void render_fullscreen();
  void scroll_fullscreen(int lines);
  void jump_prompt(int direction);
  void adjust_prompt_lines(std::size_t erased);
  [[nodiscard]] std::vector<std::string> footer_lines(std::size_t width, std::size_t& cursor_column,
                                                      std::size_t& cursor_row,
                                                      std::vector<FooterHit>* hits = nullptr);

  [[nodiscard]] StatusInfo status_info() const;
  [[nodiscard]] std::string status_line() const;
  [[nodiscard]] std::size_t usable_width() const;
  [[nodiscard]] std::string paint(std::string_view text, const char* code) const;
  [[nodiscard]] const char* c_dim() const { return theme_.dim.c_str(); }
  [[nodiscard]] const char* c_accent() const { return theme_.accent.c_str(); }
  [[nodiscard]] const char* c_success() const { return theme_.success.c_str(); }
  [[nodiscard]] const char* c_error() const { return theme_.error.c_str(); }
  [[nodiscard]] const char* c_warning() const { return theme_.warning.c_str(); }
  [[nodiscard]] const char* c_tool() const { return theme_.tool.c_str(); }

  agent::AgentLoop& loop_;
  session::Session& session_;
  runtime::Runtime& runtime_;
  context::Resources resources_;
  std::string model_;
  std::filesystem::path cwd_;
  // 启动时读取一次；状态栏每帧复用，避免反复访问磁盘。
  std::string git_branch_;
  std::string initial_prompt_;
  std::vector<provider::Json> pending_images_;
  Theme theme_;
  Keybindings keybindings_;
  std::string last_delta_channel_;
  // thinking 增量按行缓冲，避免 steering footer 重绘把半行截断。
  std::string thinking_pending_;
  // 工具流式输出（bash 等）：按行缓冲，超限后停止渲染。
  SearchState search_;
  std::string tool_stream_id_;
  std::string tool_stream_pending_;
  std::size_t tool_stream_lines_ = 0;
  bool tool_streamed_ = false;
  bool tool_stream_truncated_ = false;
  // 流式工具输出起始行（header 之后），用于折叠块索引。
  std::size_t tool_stream_start_line_ = 0;

  RawTerminal terminal_;
  LineEditor editor_;
  KeyParser parser_;
  MarkdownRenderer markdown_;
  PickerManager pickers_;
  void update_model_filter();
  void update_session_filter();
  void commit_session_rename();
  void delete_selected_session();
  void update_tree_filter();
  void rebuild_tree_visible();
  void commit_tree_label();
  void open_settings();
  void move_settings(int delta);
  void apply_setting(bool forward);
  void open_scoped_models();
  void move_scoped_models(int delta);
  void toggle_scoped_model();
  void save_scoped_models();
  void show_plugins();
  void open_login();
  void move_login(int delta);
  void begin_login_key();
  void save_login_key();
  void logout_provider(const std::string& provider);
  std::filesystem::path resume_path_;
  SessionAction session_action_ = SessionAction::None;
  bool open_resume_picker_ = false;
  bool show_startup_ = true;
  std::string session_note_;
  std::vector<std::string> file_index_;
  bool file_index_ready_ = false;

  // 保护 stdout 与 TUI 渲染模型（transcript_/tool_view_/search_）。
  // 渲染事件在 worker 线程、点击/滚动在主线程，统一用这把递归锁串行化；
  // 递归是因为 emit_* 内部会再取锁并可能触发 render_fullscreen。
  mutable std::recursive_mutex io_;
  bool color_ = true;
  bool at_line_start_ = true;
  bool footer_drawn_ = false;
  // 上次绘制时光标在输入区内的相对行（0-based），用于擦除与光标定位。
  std::size_t footer_cursor_row_ = 0;
  bool working_line_ = false;
  bool fullscreen_ = false;
  bool working_ = false;
  // 是否隐藏后续 thinking 输出（Ctrl+T；已输出的历史不回改）。
  bool hide_thinking_ = false;
  // 渲染性能统计（PITH_TUI_STATS=1）：footer 显示并在退出时打印汇总。
  bool tui_stats_ = false;
  std::size_t frame_count_ = 0;
  double frame_last_ms_ = 0.0;
  double frame_total_ms_ = 0.0;
  double frame_max_ms_ = 0.0;
  std::size_t frame_slow_ = 0;
  // regular 模式是否插入终端内联图片预览。
  bool show_images_ = true;
  // 双击 Ctrl+C 退出 / 双击空 Esc 打开会话树。
  std::chrono::steady_clock::time_point last_ctrl_c_{};
  bool last_ctrl_c_valid_ = false;
  std::chrono::steady_clock::time_point last_escape_{};
  bool last_escape_valid_ = false;
  std::size_t footer_rule_width_ = 0;
  TranscriptModel transcript_;
  ToolView tool_view_;
  // notices.cacheMisses：上一次 assistant 响应的 prompt cache 命中样本。
  std::optional<CacheUsageSample> last_cache_sample_;
  // OSC 7501/7577 终端协议状态。
  std::optional<std::string> resume_token_;
  bool program_status_ = false;
  std::string last_status_sequence_;
  void apply_tool_expansion(bool expanded);
  // 生成单个工具块在展开/折叠状态下的渲染行。
  [[nodiscard]] std::vector<std::string> tool_block_lines(std::size_t index,
                                                          bool expanded) const;
  // 点击 transcript 行：命中工具块则切换，返回是否命中。
  bool toggle_tool_block_at(std::size_t line);
  // 最近一次 fullscreen 渲染的脚注顶部行（1-based）与命中表。
  std::size_t footer_top_row_ = 0;
  std::vector<FooterHit> footer_hits_;
  // 鼠标按下时命中的脚注目标；释放时若同一目标则激活。
  FooterHit mouse_pressed_;
  Selection selection_;
  std::atomic_bool running_{false};
  // 当前 worker 是否接受 steering（agent run 为 true，shell/分支切换为 false）。
  std::atomic_bool steerable_{false};
  // 运行中用户已开始输入；用于决定是否在 regular 模式重绘输入区。
  std::atomic_bool steering_active_{false};
  // 权限确认状态。pending 为原子供主循环判断；字段由 io_ 保护。
  std::atomic_bool permission_pending_{false};
  std::mutex permission_mutex_;
  std::condition_variable permission_cv_;
  // nullopt = 未决定；false 是合法的“拒绝”。
  std::optional<bool> permission_answer_;
  std::string permission_tool_;
  std::string permission_reason_;
  provider::Json permission_args_ = provider::Json::object();
  // 插件 UI 请求（select/input）。pending 供主循环判断；字段由 io_ 保护。
  PluginUiState plugin_ui_;
  std::atomic_bool plugin_ui_pending_{false};
  // 同一时间只允许一个插件 UI 对话；其余请求排队等待。
  std::mutex plugin_ui_serial_mutex_;
  std::mutex plugin_ui_mutex_;
  std::condition_variable plugin_ui_cv_;
  bool plugin_ui_done_ = false;
  Result<provider::Json> plugin_ui_answer_ = provider::Json::object();
  std::atomic_bool shell_abort_{false};
  // 启动时等待项目 trust 决策（y/N）。
  bool trust_prompt_active_ = false;
  bool quit_ = false;
  bool abort_notified_ = false;
  std::atomic_bool prompt_dirty_{false};

  std::thread worker_;
  std::unique_ptr<platform::WakeupPipe> wakeup_;
  std::unique_ptr<platform::InputWait> input_wait_;
};

} // namespace pi::tui
