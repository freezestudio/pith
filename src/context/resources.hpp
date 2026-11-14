#pragma once

// Skills 与 Prompt Templates：发现、frontmatter 解析、斜杠命令展开。

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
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

struct Resources {
  std::vector<Skill> skills;
  std::vector<PromptTemplate> templates;
  std::vector<std::string> warnings;
};

[[nodiscard]] Resources load_resources(const std::filesystem::path& agent_dir,
                                       const std::filesystem::path& cwd,
                                       const std::vector<std::string>& skill_paths,
                                       const std::vector<std::string>& template_paths,
                                       bool load_skills, bool load_templates,
                                       bool load_project = true);

// system prompt 中 <skills> section 的内容（不含外层标签）。
[[nodiscard]] std::string format_skills_prompt(const std::vector<Skill>& skills);

// 展开 /skill:name 与模板命令；不是已知命令时返回 nullopt。
[[nodiscard]] std::optional<std::string> expand_input(std::string_view input,
                                                      const Resources& resources);

} // namespace pi::context
