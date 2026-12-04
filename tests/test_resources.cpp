#include "context/resources.hpp"
#include "platform/process.hpp"
#include "base/fs.hpp"
#include "session/store.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-resources-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void write_file(const std::filesystem::path& path, std::string_view content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void test_resources() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  const auto cwd = dir.path / "project";

  write_file(agent / "skills" / "pdf" / "SKILL.md", R"(---
name: pdf-tools
description: Extract text from PDF files.
---

# PDF tools

Read references/formats.md first.
)");
  write_file(cwd / ".pi" / "skills" / "review" / "SKILL.md", R"(---
name: review
description: Review code changes.
---

Review carefully.
)");
  write_file(agent / "prompts" / "review.md", R"(---
description: Review staged changes
argument-hint: "[focus]"
---
Review the staged changes. Focus on ${1:-correctness}.
All args: $@. Second: $2.
)");
  write_file(cwd / ".pi" / "prompts" / "explain.md", "Explain the code.\n");

  const auto resources = pi::context::load_resources(agent, cwd / ".pi", {}, {}, true, true);
  check(resources.skills.size() == 2, "resources: 加载两个 skill");
  check(resources.templates.size() == 2, "resources: 加载两个模板");
  check(resources.skills[0].name == "pdf-tools", "resources: skill frontmatter name");
  check(resources.skills[0].description == "Extract text from PDF files.",
        "resources: skill description");
  check(resources.skills[1].name == "review", "resources: 项目 skill");

  const std::string prompt = pi::context::format_skills_prompt(resources.skills);
  check(prompt.find("<available_skills>") != std::string::npos, "resources: skills prompt");
  check(prompt.find("pdf-tools") != std::string::npos, "resources: skills 名称");

  const auto skill = pi::context::expand_input("/skill:pdf-tools focus on tables", resources);
  check(skill && *skill, "resources: /skill 展开");
  if (skill && *skill) {
    check((*skill)->find("<skill name=\"pdf-tools\"") != std::string::npos,
          "resources: skill 标签");
    check((*skill)->find("Read references/formats.md first.") != std::string::npos,
          "resources: skill 正文");
    check((*skill)->find("focus on tables") != std::string::npos, "resources: skill 参数");
  }

  const auto expanded = pi::context::expand_input("/review src/api", resources);
  check(expanded && *expanded, "resources: 模板展开");
  if (expanded && *expanded) {
    check((*expanded)->find("Focus on src/api.") != std::string::npos, "resources: $1");
    check((*expanded)->find("All args: src/api.") != std::string::npos, "resources: $@");
    check((*expanded)->find("Second: .") != std::string::npos, "resources: 缺省 $2");
  }

  const auto fallback = pi::context::expand_input("/review", resources);
  check(fallback && *fallback &&
            (*fallback)->find("Focus on correctness.") != std::string::npos,
        "resources: 默认值");

  const auto unknown = pi::context::expand_input("/unknown", resources);
  check(unknown && !*unknown, "resources: 未知命令");
  const auto plain = pi::context::expand_input("普通消息", resources);
  check(plain && !*plain, "resources: 非命令");

  const auto disabled = pi::context::load_resources(agent, cwd / ".pi", {}, {}, false, false);
  check(disabled.skills.empty() && disabled.templates.empty(), "resources: 可关闭");
}

void test_inherit_merge() {
  TempDir dir;
  const auto primary_agent = dir.path / "pith-agent";
  const auto primary_project = dir.path / "project" / ".pith";
  const auto fallback_agent = dir.path / "pi-agent";
  const auto fallback_project = dir.path / "project" / ".pi";
  write_file(primary_agent / "skills" / "same" / "SKILL.md", "---\nname: same\n---\nprimary\n");
  write_file(primary_agent / "skills" / "only-primary" / "SKILL.md",
             "---\nname: only-primary\n---\nprimary\n");
  write_file(primary_project / "skills" / "project" / "SKILL.md",
             "---\nname: project\n---\nprimary\n");
  write_file(fallback_agent / "skills" / "same" / "SKILL.md", "---\nname: same\n---\nfallback\n");
  write_file(fallback_agent / "skills" / "only-fallback" / "SKILL.md",
             "---\nname: only-fallback\n---\nfallback\n");
  write_file(fallback_project / "skills" / "project" / "SKILL.md",
             "---\nname: project\n---\nfallback\n");
  write_file(fallback_agent / "prompts" / "fallback.md", "Fallback prompt.\n");

  auto primary = pi::context::load_resources(primary_agent, primary_project, {}, {}, true, true);
  const auto fallback =
      pi::context::load_resources(fallback_agent, fallback_project, {}, {}, true, true);
  pi::context::merge_resources(primary, fallback);

  check(primary.skills.size() == 4, "merge: skills 合并数量");
  bool same_primary = false;
  bool has_fallback = false;
  for (const auto& skill : primary.skills) {
    if (skill.name == "same") {
      same_primary = pi::fs::to_utf8(skill.file_path).find("pith-agent") != std::string::npos;
    }
    if (skill.name == "only-fallback") {
      has_fallback = true;
    }
  }
  check(same_primary, "merge: 同名 skill primary 优先");
  check(has_fallback, "merge: fallback skill 补入");
  check(primary.templates.size() == 1, "merge: fallback prompt 补入");
}

void test_mcp_prompt_expansion() {
  pi::context::Resources resources;
  pi::context::McpPrompt prompt;
  prompt.server = "fake";
  prompt.name = "greet";
  prompt.command = "mcp__fake__greet";
  prompt.description = "Greet";
  prompt.arguments = {pi::context::McpPromptArgument{"who", "person", true},
                      pi::context::McpPromptArgument{"style", "tone", false}};
  resources.mcp_prompts.push_back(prompt);

  std::vector<std::pair<std::string, std::string>> seen;
  resources.expand_mcp_prompt = [&](const pi::context::McpPrompt&,
                                    const std::vector<std::pair<std::string, std::string>>& args)
      -> pi::Result<std::string> {
    seen = args;
    return std::string{"<mcp>expanded</mcp>"};
  };

  auto out = pi::context::expand_input("/mcp__fake__greet Ada brief", resources);
  check(out && *out, "mcp prompt: 位置参数展开");
  check(seen.size() == 2 && seen[0].first == "who" && seen[0].second == "Ada" &&
            seen[1].first == "style" && seen[1].second == "brief",
        "mcp prompt: 参数映射");

  seen.clear();
  out = pi::context::expand_input("/mcp__fake__greet who=Ada style=warm", resources);
  check(out && *out && seen.size() == 2 && seen[1].second == "warm", "mcp prompt: key=value");

  out = pi::context::expand_input("/mcp__fake__greet style=warm", resources);
  check(!out && out.error().message.find("缺少必填参数") != std::string::npos,
        "mcp prompt: 缺少必填参数");

  out = pi::context::expand_input("/mcp__fake__greet who=Ada nope=x", resources);
  check(!out && out.error().message.find("未知参数") != std::string::npos,
        "mcp prompt: 未知参数");

  out = pi::context::expand_input("/mcp__fake__greet Ada brief extra", resources);
  check(!out && out.error().message.find("参数过多") != std::string::npos,
        "mcp prompt: 参数过多");

  out = pi::context::expand_input("/mcp__fake__greet Ada=1", resources);
  check(!out && !out.error().message.empty(), "mcp prompt: 混用参数报错");

  pi::context::McpPrompt noargs;
  noargs.command = "mcp__fake__noargs";
  resources.mcp_prompts.push_back(noargs);
  out = pi::context::expand_input("/mcp__fake__noargs x", resources);
  check(!out && out.error().message.find("不接受参数") != std::string::npos,
        "mcp prompt: 不接受参数");

  resources.expand_mcp_prompt = {};
  out = pi::context::expand_input("/mcp__fake__greet Ada", resources);
  check(!out && out.error().message.find("不可用") != std::string::npos,
        "mcp prompt: 未注入 expander");

  const auto unknown_command = pi::context::expand_input("/not-a-command", resources);
  check(unknown_command && !*unknown_command, "mcp prompt: 未知命令不报错");
}

void test_agent_skill_locations() {
  const char* saved_home = std::getenv("HOME");
  const std::string saved_home_text = saved_home != nullptr ? saved_home : "";
  TempDir home;
  const auto repo = home.path / "repo";
  write_file(home.path / ".agents" / "skills" / "global" / "SKILL.md",
             "---\nname: global\ndescription: |\n  Global first line\n  Global second line\n---\nBody\n");
  write_file(home.path / ".agents" / "skills" / "collection" / "nested" / "SKILL.md",
             "---\nname: nested\ndescription: Nested\n---\nBody\n");
  write_file(repo / ".agents" / "skills" / "shared" / "SKILL.md",
             "---\nname: shared\ndescription: Root\n---\nBody\n");
  write_file(repo / "pkg" / ".agents" / "skills" / "shared" / "SKILL.md",
             "---\nname: shared\ndescription: Nested\n---\nBody\n");
  write_file(repo / "other" / ".agents" / "skills" / "other" / "SKILL.md",
             "---\nname: other\ndescription: Other\n---\nBody\n");
  std::filesystem::create_directories(repo / ".git");
  pi::platform::set_env("HOME", pi::fs::to_utf8(home.path));
  pi::platform::set_env("USERPROFILE", pi::fs::to_utf8(home.path));

  pi::context::Resources resources;
  pi::context::load_agent_skills(resources, repo / "pkg", true);
  check(resources.skills.size() == 3, "agent skills: 全局 + 项目");
  bool shared_nested = false;
  bool block_description = false;
  bool nested_collection = false;
  for (const auto& skill : resources.skills) {
    if (skill.name == "shared") {
      shared_nested = skill.description == "Nested";
    }
    if (skill.name == "global") {
      block_description = skill.description.find("Global first line\nGlobal second line") !=
                          std::string::npos;
    }
    if (skill.name == "nested") {
      nested_collection = true;
    }
    check(skill.name != "other", "agent skills: 不加载旁支目录");
  }
  check(shared_nested, "agent skills: 近端同名覆盖远端");
  check(block_description, "agent skills: YAML 块描述");
  check(nested_collection, "agent skills: 递归发现嵌套 skill");

  pi::context::Resources user_only;
  pi::context::load_agent_skills(user_only, repo / "pkg", false);
  check(user_only.skills.size() == 2, "agent skills: 未信任时只加载用户级");
  check(std::ranges::none_of(user_only.skills,
                             [](const auto& skill) { return skill.name == "shared"; }),
        "agent skills: 未信任时不加载项目级");

  if (saved_home != nullptr) {
    pi::platform::set_env("HOME", saved_home_text.c_str());
    pi::platform::set_env("USERPROFILE", saved_home_text.c_str());
  } else {
    pi::platform::unset_env("HOME");
    pi::platform::unset_env("USERPROFILE");
  }
}

void test_skill_limits() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  for (int i = 0; i < 600; ++i) {
    char name[32];
    std::snprintf(name, sizeof(name), "skill-%04d", i);
    write_file(agent / "skills" / name / "SKILL.md",
               std::string{"---\nname: "} + name + "\ndescription: cap\n---\nBody\n");
  }
  const auto resources = pi::context::load_resources(agent, {}, {}, {}, true, false);
  // kMaxSkills = 512：超出的条目应被稳定截断，而不是无界增长。
  check(resources.skills.size() == 512, "resources: 技能数量上限 512");
  check(resources.skills.front().name == "skill-0000", "resources: 截断保留排序靠前的技能");
}

void test_explicit_paths() {
  TempDir dir;
  write_file(dir.path / "extra" / "my-skill" / "SKILL.md",
             "---\nname: extra\ndescription: Extra skill\n---\nBody\n");
  write_file(dir.path / "tpl.md", "---\ndescription: T\n---\nDo ${1:-it}.\n");

  const auto resources = pi::context::load_resources({}, dir.path, {pi::fs::to_utf8((dir.path / "extra"))},
                                                     {pi::fs::to_utf8((dir.path / "tpl.md"))}, true, true);
  check(resources.skills.size() == 1 && resources.skills[0].name == "extra",
        "resources: --skill 目录");
  check(resources.templates.size() == 1 && resources.templates[0].name == "tpl",
        "resources: --prompt-template 文件");
  const auto expanded = pi::context::expand_input("/tpl now", resources);
  check(expanded && *expanded && (*expanded)->find("Do now.") != std::string::npos,
        "resources: 显式模板展开");
}

} // namespace

int main() {
  test_resources();
  test_inherit_merge();
  test_mcp_prompt_expansion();
  test_agent_skill_locations();
  test_skill_limits();
  test_explicit_paths();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("resources: all checks passed");
  return 0;
}
