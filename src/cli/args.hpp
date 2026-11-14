#pragma once

// CLI 参数解析。纯字符串处理，不依赖第三方库。

#include <filesystem>
#include <string>

namespace pi::cli {

struct Options {
  std::string prompt;
  // print：只输出最终文本；json：逐行输出事件；rpc：JSONL 双向协议；tui：交互界面。
  std::string mode = "print";
  // 显式 -p/--print；无 prompt 的 TTY 默认进 TUI。
  bool print_forced = false;
  // openai（Chat Completions）或 anthropic（Messages）。
  std::string api = "openai";

  std::filesystem::path session_path;
  bool continue_latest = false;
  bool list_sessions = false;

  std::string model = "deepseek-flash";
  std::string base_url = "https://api.deepseek.com";
  std::string api_key; // 空则读 DEEPSEEK_API_KEY
  // 追加到 system prompt（--system / --append-system-prompt）。
  std::string system;
  // 替换默认 preamble（--system-prompt）。
  std::string system_prompt;
  // 是否加载 AGENTS.md / CLAUDE.md。
  bool load_context_files = true;
  bool thinking = true;
  std::string effort = "high";
  int max_turns = 50;
  // 上下文压缩与 provider 重试。
  bool auto_compaction = true;
  int context_window = 1'000'000;
  int reserve_tokens = 16'384;
  int keep_recent_tokens = 20'000;
  int max_retries = 3;

  std::filesystem::path cwd;
  std::filesystem::path session_dir;

  bool help = false;
  bool version = false;
  bool selftest = false;
};

struct ParseResult {
  Options options;
  std::string error;
};

[[nodiscard]] ParseResult parse_args(int argc, char** argv);

[[nodiscard]] std::string help_text();

} // namespace pi::cli
