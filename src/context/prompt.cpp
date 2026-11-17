#include "context/prompt.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace pi::context {

namespace {

constexpr std::uintmax_t kMaxContextFileBytes = 1024 * 1024;
const std::vector<std::string_view> kContextFilenames = {"AGENTS.override.md", "AGENTS.md",
                                                         "AGENTS.MD", "CLAUDE.md", "CLAUDE.MD"};

std::string read_text(const std::filesystem::path& path, std::uintmax_t& size) {
  std::error_code ec;
  size = std::filesystem::file_size(path, ec);
  if (ec || size > kMaxContextFileBytes) {
    return {};
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return {};
  }
  std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  // 去掉 UTF-8 BOM。
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
    text.erase(0, 3);
  }
  return text;
}

std::optional<ContextFile> load_from_dir(const std::filesystem::path& dir) {
  for (const auto name : kContextFilenames) {
    const auto path = dir / name;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
      continue;
    }
    std::uintmax_t size = 0;
    std::string content = read_text(path, size);
    if (size > kMaxContextFileBytes) {
      continue;
    }
    return ContextFile{path, std::move(content)};
  }
  return std::nullopt;
}

std::string tagged(std::string_view name, const std::string& body) {
  return "<" + std::string{name} + ">\n" + body + "\n</" + std::string{name} + ">";
}

const ToolInfo* find_tool(const std::vector<ToolInfo>& tools, std::string_view name) {
  const auto it = std::find_if(tools.begin(), tools.end(),
                               [&](const ToolInfo& tool) { return tool.name == name; });
  return it == tools.end() ? nullptr : &*it;
}

std::string first_line(std::string_view text) {
  const auto newline = text.find('\n');
  return std::string{text.substr(0, newline == std::string_view::npos ? text.size() : newline)};
}

std::string render_tools(const std::vector<ToolInfo>& tools) {
  std::string body;
  for (const auto& tool : tools) {
    if (tool.snippet.empty()) {
      continue;
    }
    if (!body.empty()) {
      body.push_back('\n');
    }
    body += "- " + tool.name + ": " + tool.snippet;
  }
  if (body.empty()) {
    body = "(none)";
  }
  body += "\n\nAdditional tools may be available.";
  return tagged("tools", body);
}

std::string render_rules(const std::vector<ToolInfo>& tools) {
  std::vector<std::string> rules;
  auto add = [&](std::string rule) {
    if (rule.empty()) {
      return;
    }
    if (std::find(rules.begin(), rules.end(), rule) == rules.end()) {
      rules.push_back(std::move(rule));
    }
  };

  const bool has_bash = find_tool(tools, "bash") != nullptr;
  const bool has_grep = find_tool(tools, "grep") != nullptr;
  const bool has_find = find_tool(tools, "find") != nullptr;
  const bool has_ls = find_tool(tools, "ls") != nullptr;
  if (has_bash && !has_grep && !has_find && !has_ls) {
    add("Use bash for file operations like ls, rg, find");
  }

  for (const auto& tool : tools) {
    for (const auto& rule : tool.guidelines) {
      add(rule);
    }
  }
  add("Be concise in your responses");
  add("Show file paths clearly when working with files");

  std::string body;
  for (const auto& rule : rules) {
    body += "- " + rule + "\n";
  }
  if (!body.empty() && body.back() == '\n') {
    body.pop_back();
  }
  return tagged("rules", body);
}

std::string render_skills(const std::vector<SkillPromptInfo>& skills) {
  if (skills.empty()) {
    return {};
  }
  std::string body =
      "The following skills provide specialized instructions for specific tasks.\n"
      "Use the read tool to load a skill's file when the task matches its description.\n"
      "Resolve relative paths against the skill's directory (parent of SKILL.md). Use absolute "
      "paths in tool calls.\n\n<available_skills>";
  for (const auto& skill : skills) {
    body += "\n  <skill>\n    <name>" + skill.name + "</name>\n    <description>" +
            skill.description + "</description>\n    <location>" + skill.location +
            "</location>\n  </skill>";
  }
  body += "\n</available_skills>";
  return tagged("skills", body);
}

std::string render_project_context(const std::vector<ContextFile>& files) {
  if (files.empty()) {
    return {};
  }
  std::string body = "Project-specific instructions and guidelines:";
  for (const auto& file : files) {
    body += "\n\n<project_instructions path=\"" + file.path.native() + "\">\n";
    body += file.content;
    if (!file.content.empty() && file.content.back() != '\n') {
      body.push_back('\n');
    }
    body += "</project_instructions>";
  }
  return tagged("project_context", body);
}

} // namespace

std::filesystem::path default_agent_dir() {
  if (const char* env = std::getenv("PITH_AGENT_DIR"); env != nullptr && *env != '\0') {
    return std::filesystem::path{env};
  }
  if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
    return std::filesystem::path{home} / ".pith";
  }
  return std::filesystem::path{".pith"};
}

std::filesystem::path pi_agent_dir() {
  if (const char* env = std::getenv("PI_CODING_AGENT_DIR"); env != nullptr && *env != '\0') {
    return std::filesystem::path{env};
  }
  if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
    return std::filesystem::path{home} / ".pi" / "agent";
  }
  return {};
}

std::vector<ContextFile> load_context_files(const std::filesystem::path& cwd,
                                            const std::filesystem::path& agent_dir,
                                            bool include_project) {
  std::vector<ContextFile> files;
  std::unordered_set<std::string> seen;

  auto add_file = [&](std::optional<ContextFile> file) {
    if (!file) {
      return;
    }
    const std::string key = file->path.native();
    if (seen.contains(key)) {
      return;
    }
    seen.insert(key);
    files.push_back(std::move(*file));
  };

  if (!agent_dir.empty()) {
    add_file(load_from_dir(agent_dir));
  }

  // 从根到 cwd 的顺序加载（与 pi 一致：越靠近 cwd 的指令越靠后）。
  std::vector<ContextFile> ancestors;
  std::error_code ec;
  auto dir = std::filesystem::absolute(cwd, ec);
  if (ec) {
    dir = cwd;
  }
  while (include_project && !dir.empty()) {
    if (auto file = load_from_dir(dir)) {
      ancestors.push_back(std::move(*file));
    }
    const auto parent = dir.parent_path();
    if (parent == dir) {
      break;
    }
    dir = parent;
  }
  for (auto it = ancestors.rbegin(); it != ancestors.rend(); ++it) {
    add_file(std::move(*it));
  }

  return files;
}

std::vector<ToolInfo> tool_infos(const std::vector<provider::ToolSpec>& tools) {
  std::vector<ToolInfo> infos;
  infos.reserve(tools.size());
  for (const auto& tool : tools) {
    ToolInfo info;
    info.name = tool.name;

    if (tool.name == "read") {
      info.snippet = "Read file contents";
      info.guidelines.push_back("Use read to examine files instead of cat or sed.");
    } else if (tool.name == "write") {
      info.snippet = "Create or overwrite files";
      info.guidelines.push_back("Use write only for new files or complete rewrites.");
    } else if (tool.name == "edit") {
      info.snippet = "Make precise file edits with exact text replacement";
      info.guidelines.push_back(
          "Use edit for targeted changes. Batch changes to one file in a single call.");
      info.guidelines.push_back(
          "Keep edits[].oldText exact, unique and non-overlapping against the original file; "
          "merge nearby changes instead of padding with large unchanged regions.");
    } else if (tool.name == "bash") {
      info.snippet = "Execute bash commands";
      info.guidelines.push_back(
          "Use bash to run builds, tests, and commands that are not covered by a dedicated tool.");
    } else if (tool.name == "grep") {
      info.snippet = "Search file contents for patterns (respects .gitignore)";
    } else if (tool.name == "find") {
      info.snippet = "Find files by glob pattern (respects .gitignore)";
    } else if (tool.name == "ls") {
      info.snippet = "List directory contents";
    } else if (tool.name == "tool_search") {
      info.snippet = "Discover and load additional tools (for example MCP tools) on demand";
      info.guidelines.push_back(
          "Some tools are not listed until loaded. Use tool_search when the task needs an MCP or "
          "external tool, then call the returned tools in the next turn.");
    } else {
      info.snippet = first_line(tool.description);
    }

    infos.push_back(std::move(info));
  }
  return infos;
}

Prompt build_prompt(const PromptOptions& options) {
  Prompt prompt;

  std::string preamble = options.custom_prompt;
  if (preamble.empty()) {
    preamble =
        "You are an expert coding assistant operating inside pith, a coding agent harness. "
        "Help users by reading files, executing commands, editing code, and writing new files.";
  }
  prompt.sections.emplace_back("preamble", std::move(preamble));
  prompt.sections.emplace_back("tools", render_tools(options.tools));
  prompt.sections.emplace_back("rules", render_rules(options.tools));

  if (!options.append_system.empty()) {
    prompt.sections.emplace_back("addendum", tagged("addendum", options.append_system));
  }

  if (options.load_context_files) {
    prompt.context_files = load_context_files(
        options.cwd, options.agent_dir.empty() ? default_agent_dir() : options.agent_dir,
        options.load_project_context);
    if (auto section = render_project_context(prompt.context_files); !section.empty()) {
      prompt.sections.emplace_back("project_context", std::move(section));
    }
  }

  if (auto skills = render_skills(options.skills); !skills.empty()) {
    prompt.sections.emplace_back("skills", std::move(skills));
  }

  std::string cwd = options.cwd.native();
  if (cwd.empty()) {
    std::error_code ec;
    cwd = std::filesystem::current_path(ec).native();
  }
  prompt.sections.emplace_back("cwd", tagged("cwd", cwd));

  return prompt;
}

std::string Prompt::render() const {
  std::string out;
  for (const auto& [name, value] : sections) {
    (void)name;
    if (!value.empty()) {
      if (!out.empty()) {
        out += "\n\n";
      }
      out += value;
    }
  }
  return out;
}

const std::string* Prompt::find(std::string_view name) const {
  for (const auto& [section_name, value] : sections) {
    if (section_name == name) {
      return &value;
    }
  }
  return nullptr;
}

} // namespace pi::context
