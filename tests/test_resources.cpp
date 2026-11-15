#include "context/resources.hpp"
#include "session/store.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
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
  check(skill.has_value(), "resources: /skill 展开");
  if (skill) {
    check(skill->find("<skill name=\"pdf-tools\"") != std::string::npos, "resources: skill 标签");
    check(skill->find("Read references/formats.md first.") != std::string::npos,
          "resources: skill 正文");
    check(skill->find("focus on tables") != std::string::npos, "resources: skill 参数");
  }

  const auto expanded = pi::context::expand_input("/review src/api", resources);
  check(expanded.has_value(), "resources: 模板展开");
  if (expanded) {
    check(expanded->find("Focus on src/api.") != std::string::npos, "resources: $1");
    check(expanded->find("All args: src/api.") != std::string::npos, "resources: $@");
    check(expanded->find("Second: .") != std::string::npos, "resources: 缺省 $2");
  }

  const auto fallback = pi::context::expand_input("/review", resources);
  check(fallback.has_value() && fallback->find("Focus on correctness.") != std::string::npos,
        "resources: 默认值");

  check(!pi::context::expand_input("/unknown", resources).has_value(), "resources: 未知命令");
  check(!pi::context::expand_input("普通消息", resources).has_value(), "resources: 非命令");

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
      same_primary = skill.file_path.string().find("pith-agent") != std::string::npos;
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
                                    const std::vector<std::pair<std::string, std::string>>& args,
                                    std::string&) -> std::optional<std::string> {
    seen = args;
    return "<mcp>expanded</mcp>";
  };

  std::string error;
  auto out = pi::context::expand_input("/mcp__fake__greet Ada brief", resources, &error);
  check(out.has_value() && error.empty(), "mcp prompt: 位置参数展开");
  check(seen.size() == 2 && seen[0].first == "who" && seen[0].second == "Ada" &&
            seen[1].first == "style" && seen[1].second == "brief",
        "mcp prompt: 参数映射");

  seen.clear();
  out = pi::context::expand_input("/mcp__fake__greet who=Ada style=warm", resources, &error);
  check(out.has_value() && seen.size() == 2 && seen[1].second == "warm", "mcp prompt: key=value");

  error.clear();
  out = pi::context::expand_input("/mcp__fake__greet style=warm", resources, &error);
  check(!out.has_value() && error.find("缺少必填参数") != std::string::npos,
        "mcp prompt: 缺少必填参数");

  error.clear();
  out = pi::context::expand_input("/mcp__fake__greet who=Ada nope=x", resources, &error);
  check(!out.has_value() && error.find("未知参数") != std::string::npos, "mcp prompt: 未知参数");

  error.clear();
  out = pi::context::expand_input("/mcp__fake__greet Ada brief extra", resources, &error);
  check(!out.has_value() && error.find("参数过多") != std::string::npos, "mcp prompt: 参数过多");

  error.clear();
  out = pi::context::expand_input("/mcp__fake__greet Ada=1", resources, &error);
  check(!out.has_value() && !error.empty(), "mcp prompt: 混用参数报错");

  pi::context::McpPrompt noargs;
  noargs.command = "mcp__fake__noargs";
  resources.mcp_prompts.push_back(noargs);
  error.clear();
  out = pi::context::expand_input("/mcp__fake__noargs x", resources, &error);
  check(!out.has_value() && error.find("不接受参数") != std::string::npos,
        "mcp prompt: 不接受参数");

  resources.expand_mcp_prompt = {};
  error.clear();
  out = pi::context::expand_input("/mcp__fake__greet Ada", resources, &error);
  check(!out.has_value() && error.find("不可用") != std::string::npos,
        "mcp prompt: 未注入 expander");

  error.clear();
  out = pi::context::expand_input("/not-a-command", resources, &error);
  check(!out.has_value() && error.empty(), "mcp prompt: 未知命令不报错");
}

void test_explicit_paths() {
  TempDir dir;
  write_file(dir.path / "extra" / "my-skill" / "SKILL.md",
             "---\nname: extra\ndescription: Extra skill\n---\nBody\n");
  write_file(dir.path / "tpl.md", "---\ndescription: T\n---\nDo ${1:-it}.\n");

  const auto resources = pi::context::load_resources({}, dir.path, {(dir.path / "extra").string()},
                                                     {(dir.path / "tpl.md").string()}, true, true);
  check(resources.skills.size() == 1 && resources.skills[0].name == "extra",
        "resources: --skill 目录");
  check(resources.templates.size() == 1 && resources.templates[0].name == "tpl",
        "resources: --prompt-template 文件");
  const auto expanded = pi::context::expand_input("/tpl now", resources);
  check(expanded.has_value() && expanded->find("Do now.") != std::string::npos,
        "resources: 显式模板展开");
}

} // namespace

int main() {
  test_resources();
  test_inherit_merge();
  test_mcp_prompt_expansion();
  test_explicit_paths();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("resources: all checks passed");
  return 0;
}
