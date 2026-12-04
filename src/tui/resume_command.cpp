#include "tui/resume_command.hpp"

#include "base/fs.hpp"
#include "config/paths.hpp"
#include "platform/fsutil.hpp"

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace pi::tui {

namespace {

bool same_path(const std::filesystem::path& left, const std::filesystem::path& right) {
  std::error_code ec;
  const auto a = std::filesystem::weakly_canonical(left, ec);
  const auto b = std::filesystem::weakly_canonical(right, ec);
  if (ec) {
    return left.lexically_normal() == right.lexically_normal();
  }
  return a == b;
}

void append_value(std::vector<std::string>& argv, const char* flag, const std::string& value) {
  if (!value.empty()) {
    argv.emplace_back(flag);
    argv.push_back(value);
  }
}

void append_list(std::vector<std::string>& argv, const char* flag,
                 const std::vector<std::string>& values) {
  if (values.empty()) {
    return;
  }
  std::string joined;
  for (const auto& value : values) {
    if (value.empty()) {
      continue;
    }
    if (!joined.empty()) {
      joined.push_back(',');
    }
    joined += value;
  }
  append_value(argv, flag, joined);
}

} // namespace

std::vector<std::string> build_resume_argv(const config::Options& options,
                                           const std::string& session_id,
                                           const std::filesystem::path& session_path) {
  std::vector<std::string> argv{"pith"};

  const std::filesystem::path default_agent = config::default_agent_dir();
  if (!options.agent_dir.empty() && !same_path(options.agent_dir, default_agent)) {
    append_value(argv, "--agent-dir", pi::fs::to_utf8(options.agent_dir));
  }
  const std::filesystem::path default_sessions = config::default_session_dir();
  if (!options.session_dir.empty() && !same_path(options.session_dir, default_sessions)) {
    append_value(argv, "--session-dir", pi::fs::to_utf8(options.session_dir));
  }

  // 默认会话目录内用 ID 恢复；外部会话文件用绝对路径。
  if (!session_path.empty() &&
      !platform::path_is_within(options.session_dir.empty() ? default_sessions : options.session_dir,
                                session_path)) {
    append_value(argv, "--session", pi::fs::to_utf8(session_path));
  } else if (!session_id.empty()) {
    append_value(argv, "--session", session_id);
  }

  if (options.no_tools) {
    argv.emplace_back("--no-tools");
  } else {
    append_list(argv, "--tools", options.tool_allow);
    append_list(argv, "--exclude-tools", options.tool_exclude);
  }
  if (options.no_builtin_tools) {
    argv.emplace_back("--no-builtin-tools");
  }
  if (!options.load_extensions) {
    argv.emplace_back("--no-extensions");
  } else {
    for (const auto& path : options.extension_paths) {
      append_value(argv, "--extension", path);
    }
  }
  if (!options.load_plugins) {
    argv.emplace_back("--no-plugins");
  } else {
    for (const auto& path : options.plugin_paths) {
      append_value(argv, "--plugin", path);
    }
  }
  if (!options.mcp_enabled) {
    argv.emplace_back("--no-mcp");
  }
  if (!options.load_context_files) {
    argv.emplace_back("--no-context-files");
  }
  if (!options.load_skills) {
    argv.emplace_back("--no-skills");
  } else {
    for (const auto& path : options.skill_paths) {
      append_value(argv, "--skill", path);
    }
  }
  if (!options.load_prompt_templates) {
    argv.emplace_back("--no-prompt-templates");
  } else {
    for (const auto& path : options.prompt_template_paths) {
      append_value(argv, "--prompt-template", path);
    }
  }
  if (!options.load_themes) {
    argv.emplace_back("--no-themes");
  } else {
    for (const auto& path : options.theme_paths) {
      append_value(argv, "--theme", path);
    }
  }
  append_value(argv, "--system-prompt", options.system_prompt);
  append_list(argv, "--models", options.models);
  if (options.project_trust_set) {
    argv.emplace_back(options.project_trusted ? "--approve" : "--no-approve");
  }
  if (options.sandbox_set) {
    append_value(argv, "--sandbox", options.sandbox);
  }
  return argv;
}

} // namespace pi::tui
