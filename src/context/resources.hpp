#pragma once

// Skills 与 Prompt Templates：发现、frontmatter 解析、斜杠命令展开。

#include "base/error.hpp"

#include "base/error.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::context {

struct Skill {
  std::string name;
  std::string description;
  std::filesystem::path file_path;
};

struct PromptTemplate {
  std::string name;
  std::string description;
  std::string argument_hint;
  std::string body;
  std::filesystem::path file_path;
};

struct McpPromptArgument {
  std::string name;
  std::string description;
  bool required = false;
};

struct McpPrompt {
  std::string server;
  std::string name;
  // 不含前导 / 的命令名：mcp__<server>__<prompt>。
  std::string command;
  std::string description;
  std::vector<McpPromptArgument> arguments;
};

// 由 runtime 注入：调用 MCP prompts/get，返回可直接发送给模型的文本。
using McpPromptExpander = std::function<Result<std::string>(
    const McpPrompt& prompt, const std::vector<std::pair<std::string, std::string>>& arguments)>;

struct Resources {
  std::vector<Skill> skills;
  std::vector<PromptTemplate> templates;
  std::vector<McpPrompt> mcp_prompts;
  McpPromptExpander expand_mcp_prompt;
  std::vector<std::string> warnings;
};

[[nodiscard]] Resources load_resources(const std::filesystem::path& agent_dir,
                                       const std::filesystem::path& project_dir,
                                       const std::vector<std::string>& skill_paths,
                                       const std::vector<std::string>& template_paths,
                                       bool load_skills, bool load_templates,
                                       bool load_project = true);

// 加载 Agent Skills 规范位置：~/.agents/skills（始终）与 cwd 祖先目录中的
// .agents/skills（include_project=true 时，向上到仓库根为止）。项目级同名
// skill 覆盖用户级；HOME 自身不视为项目目录。
void load_agent_skills(Resources& resources, const std::filesystem::path& cwd,
                       bool include_project);

// 低优先级只读资源合并：primary 已有的 name 不覆盖。
void merge_resources(Resources& primary, const Resources& fallback);

// system prompt 中 <skills> section 的内容（不含外层标签）。
[[nodiscard]] std::string format_skills_prompt(const std::vector<Skill>& skills);

// 展开 /skill:name、模板命令与 MCP prompt 命令。
// 成功时 optional 为空表示“不是已知命令”；已知命令执行失败返回 Error。
[[nodiscard]] Result<std::optional<std::string>>
expand_input(std::string_view input, const Resources& resources);

} // namespace pi::context
