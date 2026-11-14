#pragma once

// main-screen TUI：滚屏对话 + 单行编辑器。
// 不使用 alt-screen，历史输出留在终端 scrollback 中。

#include "agent/loop.hpp"
#include "cli/runtime.hpp"
#include "context/resources.hpp"
#include "session/store.hpp"
#include "tui/key_parser.hpp"
#include "tui/line_editor.hpp"
#include "tui/terminal.hpp"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

namespace pi::tui {

class App {
public:
  App(agent::AgentLoop& loop, session::Session& session, cli::Runtime& runtime,
      context::Resources resources, std::string model, std::filesystem::path cwd);
  ~App();

  App(const App&) = delete;
  App& operator=(const App&) = delete;

  int run();

private:
  void print_banner();
  void redraw_prompt();
  void submit();
  void handle_key(const Key& key);
  void handle_idle_key(const Key& key);

  void render_event(const agent::AgentEvent& event);
  void run_agent(std::string text);

  void emit_text(std::string_view text);
  void emit_line(const std::string& text);
  void ensure_newline();
  void notify_abort();
  void wake_main() const;

  [[nodiscard]] std::string paint(std::string_view text, const char* code) const;

  agent::AgentLoop& loop_;
  session::Session& session_;
  cli::Runtime& runtime_;
  context::Resources resources_;
  std::string model_;
  std::filesystem::path cwd_;

  RawTerminal terminal_;
  LineEditor editor_;
  KeyParser parser_;

  std::mutex io_;
  bool color_ = true;
  bool at_line_start_ = true;
  std::atomic_bool running_{false};
  bool quit_ = false;
  bool abort_notified_ = false;
  std::atomic_bool prompt_dirty_{false};

  std::thread worker_;
  int wake_read_ = -1;
  int wake_write_ = -1;
};

} // namespace pi::tui
