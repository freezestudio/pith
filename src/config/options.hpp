#pragma once

// 运行配置：CLI、settings、models.json 的统一输入。
//
// 解析逻辑仍在 cli/args；本文件只定义数据结构，供 runtime/前端共享。

#include <filesystem>
#include <string>
#include <vector>

namespace pi::config {

struct Options {
  std::string prompt;
  // print：只输出最终文本；json：逐行输出事件；rpc：JSONL 双向协议；tui：交互界面。
  std::string mode = "print";
  // regular / fullscreen；settings.tuiMode 可在未显式设置时生效。
  std::string tui_mode = "fullscreen";
  bool tui_mode_set = false;
  // 显式 -p/--print；无 prompt 的 TTY 默认进 TUI。
  bool print_forced = false;
  // openai（Chat Completions）或 anthropic（Messages）。
  std::string api = "openai";
  std::string provider;

  std::filesystem::path session_path;
  std::string session_id;
  std::string session_name;
  bool session_name_set = false;
  std::string fork_ref;
  bool continue_latest = false;
  bool resume = false;
  bool no_session = false;
  bool list_sessions = false;
  bool list_models = false;
  std::string list_models_search;
  bool export_html = false;
  std::filesystem::path export_input;

  std::string model = "deepseek-flash";
  // Ctrl+P 循环集合的模式（逗号分隔，支持通配/子串）。
  std::vector<std::string> models;
  std::string base_url = "https://api.deepseek.com";
  std::string api_key; // 空则读 DEEPSEEK_API_KEY
  // `@file` 参数（去掉前导 @）。
  std::vector<std::string> file_args;
  // 是否由 CLI 显式提供；models.json 只在其未设置时生效。
  bool model_set = false;
  bool provider_set = false;
  bool api_set = false;
  bool base_url_set = false;
  bool api_key_set = false;
  bool context_window_set = false;
  // 追加到 system prompt（--system / --append-system-prompt）。
  std::string system;
  // 替换默认 preamble（--system-prompt）。
  std::string system_prompt;
  // 是否加载 AGENTS.md / CLAUDE.md。
  bool load_context_files = true;
  // skills / prompt templates。
  bool load_skills = true;
  bool load_prompt_templates = true;
  bool mcp_enabled = true;
  // MCP 工具默认延迟声明，由 tool_search 加载；--no-defer-mcp-tools 恢复全量声明。
  bool defer_mcp_tools = true;
  // 项目 trust：未指定时读取 trust.json；-a/-na 强制覆盖本次运行。
  bool project_trust_set = false;
  bool project_trusted = false;
  // 工具白/黑名单（名称支持 * ? 通配，+/- 前缀表示增删）。
  bool no_tools = false;
  bool no_builtin_tools = false;
  std::vector<std::string> tool_allow;
  std::vector<std::string> tool_exclude;
  // 工具批次执行方式：parallel（默认）/ sequential。
  std::string tool_execution = "parallel";
  bool tool_execution_set = false;
  // prompt cache：none/short/long；空表示按模型 API 选择默认值。
  std::string cache_retention;
  bool cache_retention_set = false;
  // 空闲 cache warming：off/idle。
  std::string cache_warming;
  bool cache_warming_set = false;
  // 工具权限默认模式：allow/ask/deny。
  std::string permission_mode;
  bool permission_mode_set = false;
  // 工作区沙箱：off / workspace。
  std::string sandbox = "off";
  bool sandbox_set = false;
  std::vector<std::string> skill_paths;
  std::vector<std::string> prompt_template_paths;
  std::vector<std::string> extension_paths;
  bool load_extensions = true;
  // 进程外插件（pith-plugin.json）。
  std::vector<std::string> plugin_paths;
  bool load_plugins = true;
  // 允许加载未签名的 native 插件（默认拒绝）。
  bool allow_unsigned_plugins = false;
  // workspace 沙箱下仍加载进程内 native 插件（默认跳过，因为宿主无法约束）。
  bool allow_unsandboxed_native_plugins = false;
  // 输出插件钩子诊断（也可用 PITH_PLUGIN_DEBUG=1）。
  bool plugin_debug = false;
  std::string use_theme;
  std::vector<std::string> theme_paths;
  bool load_themes = true;
  std::vector<std::string> keybinding_paths;
  bool load_keybindings = true;
  bool thinking = true;
  // 用户是否显式指定了 thinking（--thinking/--effort/--no-thinking）。
  bool thinking_set = false;
  // 用户选择的原始级别（off/minimal/low/medium/high/xhigh/max）。
  std::string thinking_level = "high";
  // 发送给 provider 的 effort（minimal→low，xhigh→max）。
  std::string effort = "high";
  // 0 表示不限制轮数（与 pi 一致）。
  int max_turns = 0;
  // 上下文压缩与 provider 重试。
  bool auto_compaction = true;
  int context_window = 1'000'000;
  int reserve_tokens = 16'384;
  int keep_recent_tokens = 20'000;
  int max_retries = 3;

  std::filesystem::path cwd;
  std::filesystem::path session_dir;
  // pith agent home；默认 ~/.pith（或 PITH_AGENT_DIR）。
  std::filesystem::path agent_dir;
  bool agent_dir_set = false;
  // 显式使用 pi 的 agent/project 目录（兼容旧行为）。
  bool compat_pi = false;
  // 只读继承 pi 的 skills/prompts/themes/keybindings。
  bool inherit_pi_resources = false;
  bool inherit_pi_resources_set = false;

  bool help = false;
  bool version = false;
  bool selftest = false;
};

} // namespace pi::config
