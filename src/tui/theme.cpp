#include "tui/theme.hpp"

#include "provider/types.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>

namespace pi::tui {

namespace {

using Json = provider::Json;

std::string lower(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

bool read_theme_file(const std::filesystem::path& path, Json& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  try {
    out = Json::parse(in);
  } catch (const std::exception&) {
    return false;
  }
  return out.is_object();
}

} // namespace

std::string ansi_for_color(std::string_view value) {
  const std::string name = lower(value);
  if (name == "default" || name == "none" || name == "reset" || name.empty()) {
    return {};
  }
  if (!value.empty() && value.front() == '\x1b') {
    return std::string{value};
  }
  if (name == "black") {
    return "\x1b[30m";
  }
  if (name == "red") {
    return "\x1b[31m";
  }
  if (name == "green") {
    return "\x1b[32m";
  }
  if (name == "yellow") {
    return "\x1b[33m";
  }
  if (name == "blue") {
    return "\x1b[34m";
  }
  if (name == "magenta") {
    return "\x1b[35m";
  }
  if (name == "cyan") {
    return "\x1b[36m";
  }
  if (name == "white") {
    return "\x1b[37m";
  }
  if (name == "brightblack" || name == "gray" || name == "grey") {
    return "\x1b[90m";
  }
  if (name == "brightred") {
    return "\x1b[91m";
  }
  if (name == "brightgreen") {
    return "\x1b[92m";
  }
  if (name == "brightyellow") {
    return "\x1b[93m";
  }
  if (name == "brightblue") {
    return "\x1b[94m";
  }
  if (name == "brightmagenta") {
    return "\x1b[95m";
  }
  if (name == "brightcyan") {
    return "\x1b[96m";
  }
  if (name == "brightwhite") {
    return "\x1b[97m";
  }
  return {};
}

const std::string& Theme::color(ColorRole role) const {
  switch (role) {
  case ColorRole::Text:
    return text;
  case ColorRole::Dim:
    return dim;
  case ColorRole::Accent:
    return accent;
  case ColorRole::Success:
    return success;
  case ColorRole::Warning:
    return warning;
  case ColorRole::Error:
    return error;
  case ColorRole::Code:
    return code;
  case ColorRole::Border:
    return border;
  case ColorRole::User:
    return user;
  case ColorRole::Assistant:
    return assistant;
  case ColorRole::Tool:
    return tool;
  case ColorRole::Status:
    return status;
  }
  return text;
}

Theme builtin_theme(std::string_view name) {
  Theme theme;
  if (lower(name) == "light") {
    theme.name = "light";
    theme.accent = "\x1b[34m";
    theme.user = "\x1b[34m";
    theme.code = "\x1b[35m";
    theme.border = "\x1b[2m";
    theme.status = "\x1b[2m";
  } else {
    theme.name = "dark";
  }
  return theme;
}

std::optional<Theme> load_theme_file(const std::filesystem::path& path, std::string& error) {
  Json raw;
  if (!read_theme_file(path, raw)) {
    error = "无法读取主题 JSON: " + path.string();
    return std::nullopt;
  }
  const std::string parent = raw.value("extends", "dark");
  Theme theme = builtin_theme(parent);
  theme.name = raw.value("name", path.stem().string());

  if (const auto colors = raw.find("colors"); colors != raw.end() && colors->is_object()) {
    const auto apply = [&](const char* key, std::string& target) {
      const auto it = colors->find(key);
      if (it != colors->end() && it->is_string()) {
        target = ansi_for_color(it->get<std::string>());
      }
    };
    apply("text", theme.text);
    apply("dim", theme.dim);
    apply("accent", theme.accent);
    apply("success", theme.success);
    apply("warning", theme.warning);
    apply("error", theme.error);
    apply("code", theme.code);
    apply("border", theme.border);
    apply("user", theme.user);
    apply("assistant", theme.assistant);
    apply("tool", theme.tool);
    apply("status", theme.status);
  }
  theme.bold_headings = raw.value("boldHeadings", theme.bold_headings);
  return theme;
}

std::optional<Theme> find_theme(std::string_view name, const std::filesystem::path& agent_dir,
                                const std::filesystem::path& project_dir, bool load_project,
                                std::string& error) {
  const std::string lowered = lower(name);
  if (lowered == "dark" || lowered == "light") {
    return builtin_theme(lowered);
  }
  if (name.empty()) {
    error = "主题名为空";
    return std::nullopt;
  }
  std::filesystem::path filename{std::string{name}};
  if (filename.extension() != ".json") {
    filename += ".json";
  }
  std::vector<std::filesystem::path> candidates;
  if (!agent_dir.empty()) {
    candidates.push_back(agent_dir / "themes" / filename);
  }
  if (load_project && !project_dir.empty()) {
    candidates.push_back(project_dir / "themes" / filename);
  }
  for (const auto& candidate : candidates) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) {
      return load_theme_file(candidate, error);
    }
  }
  error = "找不到主题: " + std::string{name};
  return std::nullopt;
}

} // namespace pi::tui
