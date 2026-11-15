#pragma once

// 系统提示词构建：默认 sections、工具清单、AGENTS.md/CLAUDE.md 项目上下文。
//
// 与 pi 的结构对齐：preamble 为无标签文本，其余 section 用同名标签包裹，
// 渲染时按插入顺序以空行连接。

#include "provider/types.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::context {

struct ContextFile {
  std::filesystem::path path;
  std::string content;
};

struct ToolInfo {
  std::string name;
  std::string snippet;
  std::vector<std::string> guidelines;
};

struct SkillPromptInfo {
  std::string name;
  std::string description;
  std::string location;
};

struct PromptOptions {
  std::filesystem::path cwd;
  // 空表示 ~/.pith（可用 PITH_AGENT_DIR 覆盖）。
  std::filesystem::path agent_dir;
  // 替换默认 preamble。
  std::string custom_prompt;
  // 作为 <addendum> 追加在 rules 之后。
  std::string append_system;
  bool load_context_files = true;
  // 是否加载项目（cwd 祖先链）的 AGENTS/CLAUDE；false 时只加载 agent 目录。
  bool load_project_context = true;
  std::vector<ToolInfo> tools;
  std::vector<SkillPromptInfo> skills;
};

struct Prompt {
  // 有序 section；preamble 之外的值已带标签。
  std::vector<std::pair<std::string, std::string>> sections;
  std::vector<ContextFile> context_files;

  [[nodiscard]] std::string render() const;
  [[nodiscard]] bool empty() const noexcept { return sections.empty(); }
  [[nodiscard]] const std::string* find(std::string_view name) const;
};

// ~/.pith，或环境变量 PITH_AGENT_DIR。
[[nodiscard]] std::filesystem::path default_agent_dir();
// pi 的 agent 目录；只在 --compat-pi / --inherit-pi-resources 时使用。
[[nodiscard]] std::filesystem::path pi_agent_dir();

// agent 目录 + cwd 祖先链的 AGENTS.override.md / AGENTS.md / CLAUDE.md。
[[nodiscard]] std::vector<ContextFile> load_context_files(const std::filesystem::path& cwd,
                                                          const std::filesystem::path& agent_dir,
                                                          bool include_project = true);

// 从工具描述推导 system prompt 中的工具摘要与规则。
[[nodiscard]] std::vector<ToolInfo> tool_infos(const std::vector<provider::ToolSpec>& tools);

[[nodiscard]] Prompt build_prompt(const PromptOptions& options);

} // namespace pi::context
