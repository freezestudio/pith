#pragma once

// Skills 与 Prompt Templates：发现、frontmatter 解析、斜杠命令展开。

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
using McpPromptExpander = std::function<std::optional<std::string>(
    const McpPrompt& prompt, const std::vector<std::pair<std::string, std::string>>& arguments,
    std::string& error)>;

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

// 低优先级只读资源合并：primary 已有的 name 不覆盖。
void merge_resources(Resources& primary, const Resources& fallback);

// system prompt 中 <skills> section 的内容（不含外层标签）。
[[nodiscard]] std::string format_skills_prompt(const std::vector<Skill>& skills);

// 展开 /skill:name、模板命令与 MCP prompt 命令；不是已知命令时返回 nullopt。
// 已知命令执行失败（缺参数、MCP 错误）时返回 nullopt 并写 error。
[[nodiscard]] std::optional<std::string>
expand_input(std::string_view input, const Resources& resources, std::string* error = nullptr);

} // namespace pi::context
