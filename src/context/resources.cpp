#include "context/resources.hpp"

#include <algorithm>
#include <ranges>
#include <cctype>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace pi::context {

namespace {

constexpr std::uintmax_t kMaxResourceBytes = 1024 * 1024;

struct ParsedMarkdown {
  std::unordered_map<std::string, std::string> fields;
  std::string body;
};

std::string trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
                           text.back() == '\n')) {
    text.remove_suffix(1);
  }
  return std::string{text};
}

std::string read_file(const std::filesystem::path& path) {
  std::error_code ec;
  if (std::filesystem::file_size(path, ec) > kMaxResourceBytes || ec) {
    return {};
  }
  std::ifstream in(path, std::ios::binary);
  return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

ParsedMarkdown parse_markdown(std::string_view text) {
  ParsedMarkdown parsed;
  std::string_view rest = text;
  if (rest.starts_with("---\r\n") || rest.starts_with("---\n")) {
    const std::size_t first_newline = rest.find('\n');
    rest.remove_prefix(first_newline + 1);
    while (!rest.empty()) {
      const std::size_t newline = rest.find('\n');
      const std::string_view line =
          newline == std::string_view::npos ? rest : rest.substr(0, newline);
      rest = newline == std::string_view::npos ? std::string_view{} : rest.substr(newline + 1);
      const std::string trimmed = trim(line);
      if (trimmed == "---") {
        break;
      }
      const std::size_t colon = trimmed.find(':');
      if (colon == std::string::npos) {
        continue;
      }
      std::string key = trim(std::string_view{trimmed}.substr(0, colon));
      std::string value = trim(std::string_view{trimmed}.substr(colon + 1));
      if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"') ||
                                (value.front() == '\'' && value.back() == '\''))) {
        value = value.substr(1, value.size() - 2);
      }
      if (!key.empty()) {
        parsed.fields[key] = std::move(value);
      }
    }
  }
  parsed.body = std::string{rest};
  return parsed;
}

// GCC 14 在 -O3 下对 std::string 的小字符串拼接/返回有 -Warray-bounds 误报
//（已知误报，见 first_line 的 truncated 返回）。仅屏蔽该函数。
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
#pragma GCC diagnostic ignored "-Wstringop-overread"
#endif
std::string first_line(std::string_view text) {
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t end = text.find('\n', start);
    const std::string line =
        trim(text.substr(start, end == std::string_view::npos ? text.size() - start : end - start));
    if (!line.empty()) {
      if (line.size() <= 80) {
        return line;
      }
      // 避免 operator+ 在 GCC 14 -O3 下触发 -Warray-bounds 误报。
      std::string truncated = line.substr(0, 80);
      truncated += "...";
      return truncated;
    }
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  return {};
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

void add_skill(Resources& resources, const std::filesystem::path& file) {
  const ParsedMarkdown parsed = parse_markdown(read_file(file));
  Skill skill;
  skill.file_path = file;
  const auto name = parsed.fields.find("name");
  skill.name = name != parsed.fields.end() ? name->second : file.parent_path().filename().native();
  const auto description = parsed.fields.find("description");
  skill.description =
      description != parsed.fields.end() ? description->second : first_line(parsed.body);
  if (skill.name.empty()) {
    return;
  }
  for (auto& existing : resources.skills) {
    if (existing.name == skill.name) {
      existing = std::move(skill);
      return;
    }
  }
  resources.skills.push_back(std::move(skill));
}

void load_skill_path(Resources& resources, const std::filesystem::path& path) {
  std::error_code ec;
  if (std::filesystem::is_regular_file(path, ec)) {
    add_skill(resources, path);
    return;
  }
  if (!std::filesystem::is_directory(path, ec)) {
    return;
  }
  if (std::filesystem::is_regular_file(path / "SKILL.md", ec)) {
    add_skill(resources, path / "SKILL.md");
    return;
  }
  std::vector<std::filesystem::path> entries;
  for (const auto& entry : std::filesystem::directory_iterator(path, ec)) {
    entries.push_back(entry.path());
  }
  std::ranges::sort(entries);
  for (const auto& entry : entries) {
    if (std::filesystem::is_directory(entry, ec)) {
      const auto file = entry / "SKILL.md";
      if (std::filesystem::is_regular_file(file, ec)) {
        add_skill(resources, file);
      }
    } else if (entry.extension() == ".md") {
      add_skill(resources, entry);
    }
  }
}

void add_template(Resources& resources, const std::filesystem::path& file) {
  const ParsedMarkdown parsed = parse_markdown(read_file(file));
  PromptTemplate prompt;
  prompt.file_path = file;
  prompt.name = file.stem().native();
  const auto description = parsed.fields.find("description");
  prompt.description =
      description != parsed.fields.end() ? description->second : first_line(parsed.body);
  const auto hint = parsed.fields.find("argument-hint");
  if (hint != parsed.fields.end()) {
    prompt.argument_hint = hint->second;
  }
  prompt.body = parsed.body;
  for (auto& existing : resources.templates) {
    if (existing.name == prompt.name) {
      existing = std::move(prompt);
      return;
    }
  }
  resources.templates.push_back(std::move(prompt));
}

void load_template_path(Resources& resources, const std::filesystem::path& path) {
  std::error_code ec;
  if (std::filesystem::is_regular_file(path, ec)) {
    add_template(resources, path);
    return;
  }
  if (!std::filesystem::is_directory(path, ec)) {
    return;
  }
  std::vector<std::filesystem::path> entries;
  for (const auto& entry : std::filesystem::directory_iterator(path, ec)) {
    if (entry.is_regular_file(ec) && entry.path().extension() == ".md") {
      entries.push_back(entry.path());
    }
  }
  std::ranges::sort(entries);
  for (const auto& file : entries) {
    add_template(resources, file);
  }
}

std::vector<std::string> split_args(std::string_view text) {
  std::vector<std::string> args;
  std::string current;
  bool in_quote = false;
  char quote = '\0';
  for (char c : text) {
    if (in_quote) {
      if (c == quote) {
        in_quote = false;
      } else {
        current.push_back(c);
      }
    } else if (c == '"' || c == '\'') {
      in_quote = true;
      quote = c;
    } else if (c == ' ' || c == '\t') {
      if (!current.empty()) {
        args.push_back(current);
        current.clear();
      }
    } else {
      current.push_back(c);
    }
  }
  if (!current.empty()) {
    args.push_back(current);
  }
  return args;
}

std::string join_args(const std::vector<std::string>& args) {
  std::string out;
  for (const auto& arg : args) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    out += arg;
  }
  return out;
}

std::string substitute(std::string_view body, const std::vector<std::string>& args) {
  std::string out;
  for (std::size_t i = 0; i < body.size(); ++i) {
    if (body[i] != '$') {
      out.push_back(body[i]);
      continue;
    }
    if (i + 1 >= body.size()) {
      out.push_back('$');
      break;
    }
    if (body[i + 1] == '@') {
      out += join_args(args);
      ++i;
      continue;
    }
    if (body.substr(i + 1).starts_with("ARGUMENTS")) {
      out += join_args(args);
      i += 9;
      continue;
    }
    if (body[i + 1] == '{') {
      const std::size_t close = body.find('}', i + 2);
      if (close != std::string_view::npos) {
        const std::string_view token = body.substr(i + 2, close - i - 2);
        const std::size_t separator = token.find(":-");
        const std::string_view head =
            separator == std::string_view::npos ? token : token.substr(0, separator);
        const std::string fallback = separator == std::string_view::npos
                                         ? std::string{}
                                         : std::string{token.substr(separator + 2)};
        if (head == "@") {
          const std::string joined = join_args(args);
          out += joined.empty() ? fallback : joined;
          i = close;
          continue;
        }
        if (!head.empty() && std::all_of(head.begin(), head.end(),
                                         [](unsigned char c) { return std::isdigit(c) != 0; })) {
          const std::size_t index = static_cast<std::size_t>(std::stoul(std::string{head}));
          if (index >= 1 && index <= args.size()) {
            out += args[index - 1];
          } else {
            out += fallback;
          }
          i = close;
          continue;
        }
      }
    }
    if (std::isdigit(static_cast<unsigned char>(body[i + 1])) != 0) {
      std::size_t end = i + 1;
      while (end < body.size() && std::isdigit(static_cast<unsigned char>(body[end])) != 0) {
        ++end;
      }
      const std::size_t index =
          static_cast<std::size_t>(std::stoul(std::string{body.substr(i + 1, end - i - 1)}));
      if (index >= 1 && index <= args.size()) {
        out += args[index - 1];
      }
      i = end - 1;
      continue;
    }
    out.push_back('$');
  }
  return out;
}

} // namespace

Resources load_resources(const std::filesystem::path& agent_dir,
                         const std::filesystem::path& project_dir,
                         const std::vector<std::string>& skill_paths,
                         const std::vector<std::string>& template_paths, bool load_skills,
                         bool load_templates, bool load_project) {
  Resources resources;
  if (load_skills) {
    if (!agent_dir.empty()) {
      load_skill_path(resources, agent_dir / "skills");
    }
    if (load_project && !project_dir.empty()) {
      load_skill_path(resources, project_dir / "skills");
    }
    for (const auto& path : skill_paths) {
      load_skill_path(resources, std::filesystem::path{path});
    }
  }
  if (load_templates) {
    if (!agent_dir.empty()) {
      load_template_path(resources, agent_dir / "prompts");
    }
    if (load_project && !project_dir.empty()) {
      load_template_path(resources, project_dir / "prompts");
    }
    for (const auto& path : template_paths) {
      load_template_path(resources, std::filesystem::path{path});
    }
  }
  return resources;
}

std::string format_skills_prompt(const std::vector<Skill>& skills) {
  if (skills.empty()) {
    return {};
  }
  std::string out =
      "The following skills provide specialized instructions for specific tasks.\n"
      "Use the read tool to load a skill's file when the task matches its description.\n"
      "Resolve relative paths against the skill's directory (parent of SKILL.md). Use absolute "
      "paths in tool calls.\n\n<available_skills>";
  for (const auto& skill : skills) {
    out += "\n  <skill>\n    <name>" + skill.name + "</name>\n    <description>" +
           skill.description + "</description>\n    <location>" + skill.file_path.native() +
           "</location>\n  </skill>";
  }
  out += "\n</available_skills>";
  return out;
}

namespace {

std::optional<std::vector<std::pair<std::string, std::string>>>
map_mcp_arguments(const McpPrompt& prompt, const std::vector<std::string>& tokens,
                  std::string& error) {
  if (prompt.arguments.empty()) {
    if (!tokens.empty()) {
      error = "MCP prompt /" + prompt.command + " 不接受参数";
      return std::nullopt;
    }
    return std::vector<std::pair<std::string, std::string>>{};
  }

  bool any_equals = false;
  bool all_equals = true;
  for (const auto& token : tokens) {
    if (token.find('=') == std::string::npos) {
      all_equals = false;
    } else {
      any_equals = true;
    }
  }
  if (any_equals && !all_equals) {
    error = "参数不能混用 key=value 与位置参数";
    return std::nullopt;
  }

  std::unordered_map<std::string, std::string> provided;
  if (all_equals && !tokens.empty()) {
    for (const auto& token : tokens) {
      const std::size_t equals = token.find('=');
      const std::string key = token.substr(0, equals);
      if (key.empty()) {
        error = "无效参数: " + token;
        return std::nullopt;
      }
      bool known = false;
      for (const auto& argument : prompt.arguments) {
        if (argument.name == key) {
          known = true;
          break;
        }
      }
      if (!known) {
        error = "未知参数: " + key;
        return std::nullopt;
      }
      if (provided.contains(key)) {
        error = "参数重复: " + key;
        return std::nullopt;
      }
      provided[key] = token.substr(equals + 1);
    }
  } else {
    if (tokens.size() > prompt.arguments.size()) {
      error = "参数过多（最多 " + std::to_string(prompt.arguments.size()) + " 个）";
      return std::nullopt;
    }
    for (std::size_t i = 0; i < tokens.size(); ++i) {
      provided[prompt.arguments[i].name] = tokens[i];
    }
  }

  std::vector<std::pair<std::string, std::string>> arguments;
  for (const auto& argument : prompt.arguments) {
    const auto it = provided.find(argument.name);
    if (it != provided.end()) {
      arguments.emplace_back(argument.name, it->second);
    } else if (argument.required) {
      error = "缺少必填参数: " + argument.name;
      return std::nullopt;
    }
  }
  return arguments;
}

} // namespace

void merge_resources(Resources& primary, const Resources& fallback) {
  for (const auto& skill : fallback.skills) {
    const bool exists = std::ranges::any_of(primary.skills,
                                    [&](const Skill& item) { return item.name == skill.name; });
    if (!exists) {
      primary.skills.push_back(skill);
    }
  }
  for (const auto& tmpl : fallback.templates) {
    const bool exists =
        std::ranges::any_of(primary.templates,
                    [&](const PromptTemplate& item) { return item.name == tmpl.name; });
    if (!exists) {
      primary.templates.push_back(tmpl);
    }
  }
  primary.warnings.insert(primary.warnings.end(), fallback.warnings.begin(),
                          fallback.warnings.end());
}

Result<std::optional<std::string>> expand_input(std::string_view input,
                                                const Resources& resources) {
  if (!input.starts_with("/")) {
    return std::optional<std::string>{};
  }
  const std::size_t space = input.find_first_of(" \t");
  const std::string_view command = input.substr(0, space);
  const std::string_view rest =
      space == std::string_view::npos ? std::string_view{} : input.substr(space + 1);

  if (command.starts_with("/skill:")) {
    const std::string name{command.substr(7)};
    for (const auto& skill : resources.skills) {
      if (skill.name != name) {
        continue;
      }
      const ParsedMarkdown parsed = parse_markdown(read_file(skill.file_path));
      std::string body = parsed.body;
      const std::string args = trim(rest);
      std::string out = "<skill name=\"" + skill.name + "\" location=\"" +
                        skill.file_path.native() + "\">\n" + trim(body) + "\n</skill>";
      if (!args.empty()) {
        out += "\n\n" + args;
      }
      return std::optional<std::string>{std::move(out)};
    }
    return std::optional<std::string>{};
  }

  const std::string name{command.substr(1)};
  for (const auto& prompt : resources.templates) {
    if (prompt.name != name) {
      continue;
    }
    const std::vector<std::string> args = split_args(rest);
    return std::optional<std::string>{substitute(prompt.body, args)};
  }

  for (const auto& prompt : resources.mcp_prompts) {
    if (prompt.command != name) {
      continue;
    }
    if (!resources.expand_mcp_prompt) {
      return fail("MCP prompt 不可用（server 未启动）");
    }
    const std::vector<std::string> tokens = split_args(rest);
    std::string map_error;
    const auto arguments = map_mcp_arguments(prompt, tokens, map_error);
    if (!arguments) {
      return fail(std::move(map_error));
    }
    auto text = resources.expand_mcp_prompt(prompt, *arguments);
    if (!text) {
      return fail(text.error().message);
    }
    return std::optional<std::string>{std::move(*text)};
  }
  return std::optional<std::string>{};
}

} // namespace pi::context
