#pragma once

// 全局 settings 与项目 trust 判定。
//
// settings.json：defaultProvider / defaultModel / defaultThinkingLevel / tuiMode
// trust.json：{ "<absolute path>": true|false }，从 cwd 向上取最近条目。

#include "base/error.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "provider/types.hpp"

namespace pi::context {

// transcript 通知开关（settings.json 的 notices.*，默认全部关闭）。
struct NoticeSettings {
  bool cache_misses = false;
  bool cache_warming = false;
  bool compaction_costs = false;
  bool reasoning_drops = false;
};

struct Settings {
  std::string default_provider;  std::string default_model;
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
  // all / one-at-a-time；空表示 pi 默认逐条。
  std::string steering_mode;
  std::string follow_up_mode;
  // 只读继承 pi 的 skills/prompts/themes/keybindings。
  bool inherit_pi_resources = false;
  bool hide_thinking_block = false;
  bool show_images = true;
  // 空表示未配置；否则覆盖 compaction.enabled。
  bool compaction_enabled_set = false;
  bool compaction_enabled = true;
  // /scoped-models 保存的 provider/id 模式；空表示使用全部模型。
  std::vector<std::string> models;
  std::string theme;
  std::vector<std::string> extensions;
  bool loaded = false;
  NoticeSettings notices;
};

[[nodiscard]] Settings load_settings(const std::filesystem::path& agent_dir);

// 更新 settings.json 的单个字段（key_path 用 '.' 分隔嵌套），保留其它字段。
// 原子写入；解析失败时不覆盖原文件。
Result<void> save_setting(const std::filesystem::path& agent_dir, std::string_view key_path,
                          const provider::Json& value);

enum class TrustDecision { Unknown, Trusted, Untrusted };

[[nodiscard]] TrustDecision get_project_trust(const std::filesystem::path& agent_dir,
                                              const std::filesystem::path& cwd);

[[nodiscard]] Result<void> save_project_trust(const std::filesystem::path& agent_dir,
                                              const std::filesystem::path& cwd, bool trusted);

// 项目是否存在需要 trust 门控的本地资源（.pi 配置 / AGENTS.md / CLAUDE.md）。
[[nodiscard]] bool
project_has_local_resources(const std::filesystem::path& cwd,
                            const std::filesystem::path& project_dir,
                            const std::filesystem::path& inherit_project_dir = {});

[[nodiscard]] bool valid_thinking_level(std::string_view level);

} // namespace pi::context
