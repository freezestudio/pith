#pragma once

// 全局 settings 与项目 trust 判定。
//
// settings.json：defaultProvider / defaultModel / defaultThinkingLevel / tuiMode
// trust.json：{ "<absolute path>": true|false }，从 cwd 向上取最近条目。

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::context {

struct Settings {
  std::string default_provider;
  std::string default_model;
  std::string default_thinking_level;
  std::string tui_mode;
  // parallel / sequential；空表示未配置。
  std::string tool_execution;
  // none / short / long；空表示按模型 API 选择默认值。
  std::string cache_retention;
  // off / idle；空表示 idle。
  std::string cache_warming;
  // 工具权限默认模式与规则（pattern → mode）。
  std::string permission_mode;
  std::vector<std::pair<std::string, std::string>> permission_tools;
  // off / workspace。
  std::string sandbox;
  // 只读继承 pi 的 skills/prompts/themes/keybindings。
  bool inherit_pi_resources = false;
  std::string theme;
  std::vector<std::string> extensions;
  bool loaded = false;
};

[[nodiscard]] Settings load_settings(const std::filesystem::path& agent_dir);

enum class TrustDecision { Unknown, Trusted, Untrusted };

[[nodiscard]] TrustDecision get_project_trust(const std::filesystem::path& agent_dir,
                                              const std::filesystem::path& cwd);

[[nodiscard]] bool save_project_trust(const std::filesystem::path& agent_dir,
                                      const std::filesystem::path& cwd, bool trusted,
                                      std::string& error);

// 项目是否存在需要 trust 门控的本地资源（.pi 配置 / AGENTS.md / CLAUDE.md）。
[[nodiscard]] bool
project_has_local_resources(const std::filesystem::path& cwd,
                            const std::filesystem::path& project_dir,
                            const std::filesystem::path& inherit_project_dir = {});

[[nodiscard]] bool valid_thinking_level(std::string_view level);

} // namespace pi::context
