#pragma once

// CLI 参数解析。纯字符串处理，不依赖第三方库。

#include <filesystem>
#include <string>

namespace pi::cli {

struct Options {
  std::string prompt;
  // print：只输出最终文本；json：逐行输出事件。
  std::string mode = "print";
  // openai（Chat Completions）或 anthropic（Messages）。
  std::string api = "openai";

  std::filesystem::path session_path;
  bool continue_latest = false;
  bool list_sessions = false;

  std::string model = "deepseek-flash";
  std::string base_url = "https://api.deepseek.com";
  std::string api_key; // 空则读 DEEPSEEK_API_KEY
  std::string system;
  bool thinking = true;
  std::string effort = "high";
  int max_turns = 50;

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
