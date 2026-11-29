#include "extension/extension.hpp"

#include "tool/bash.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <random>
#include <system_error>

namespace pi::extension {

namespace {

using Json = provider::Json;

std::string shell_quote(std::string_view value) {
  std::string out = "'";
  for (char c : value) {
    if (c == '\'') {
      out += "'\\''";
    } else {
      out.push_back(c);
    }
  }
  out.push_back('\'');
  return out;
}

std::string temp_path(std::string_view prefix) {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  static thread_local std::uniform_int_distribution<std::uint64_t> dist;
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(dist(rng)));
  return (std::filesystem::temp_directory_path() / (std::string{prefix} + buffer + ".json"))
      .native();
}

bool write_json_file(const std::string& path, const Json& value) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return false;
  }
  out << value.dump();
  out.flush();
  return static_cast<bool>(out);
}

std::vector<std::string> string_or_array(const Json& value) {
  std::vector<std::string> out;
  if (value.is_string()) {
    if (!value.get<std::string>().empty()) {
      out.push_back(value.get<std::string>());
    }
  } else if (value.is_array()) {
    for (const auto& item : value) {
      if (item.is_string() && !item.get<std::string>().empty()) {
        out.push_back(item.get<std::string>());
      }
    }
  }
  return out;
}

void load_file(const std::filesystem::path& path, Set& set) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    set.warnings.push_back("扩展无法读取: " + path.native());
    return;
  }
  Json raw;
  try {
    raw = Json::parse(in);
  } catch (const std::exception& e) {
    set.warnings.push_back("扩展 JSON 解析失败 " + path.native() + ": " + e.what());
    return;
  }
  if (!raw.is_object()) {
    set.warnings.push_back("扩展不是 JSON 对象: " + path.native());
    return;
  }
  const std::string label = raw.value("name", path.stem().native());

  if (const auto tools = raw.find("tools"); tools != raw.end() && tools->is_array()) {
    for (const auto& item : *tools) {
      if (!item.is_object()) {
        continue;
      }
      ToolSpec spec;
      spec.name = item.value("name", "");
      spec.command = item.value("command", "");
      if (spec.name.empty() || spec.command.empty()) {
        set.warnings.push_back("扩展工具缺少 name/command: " + label);
        continue;
      }
      spec.description = item.value("description", "Extension tool " + spec.name);
      if (const auto parameters = item.find("parameters");
          parameters != item.end() && parameters->is_object()) {
        spec.parameters = *parameters;
      } else {
        spec.parameters = Json{{"type", "object"}, {"properties", Json::object()}};
      }
      spec.timeout_seconds = item.value("timeoutSeconds", 0);
      auto existing = std::find_if(set.tools.begin(), set.tools.end(),
                                   [&](const ToolSpec& tool) { return tool.name == spec.name; });
      if (existing != set.tools.end()) {
        *existing = spec;
      } else {
        set.tools.push_back(std::move(spec));
      }
    }
  }

  if (const auto commands = raw.find("commands"); commands != raw.end() && commands->is_array()) {
    for (const auto& item : *commands) {
      if (!item.is_object()) {
        continue;
      }
      CommandSpec spec;
      spec.name = item.value("name", "");
      if (!spec.name.empty() && spec.name.front() == '/') {
        spec.name.erase(spec.name.begin());
      }
      spec.description = item.value("description", "");
      spec.body = item.value("prompt", item.value("body", item.value("template", "")));
      if (spec.name.empty() || spec.body.empty()) {
        set.warnings.push_back("扩展命令缺少 name/prompt: " + label);
        continue;
      }
      auto existing =
          std::find_if(set.commands.begin(), set.commands.end(),
                       [&](const CommandSpec& command) { return command.name == spec.name; });
      if (existing != set.commands.end()) {
        *existing = spec;
      } else {
        set.commands.push_back(std::move(spec));
      }
    }
  }

  if (const auto hooks = raw.find("hooks"); hooks != raw.end() && hooks->is_object()) {
    if (const auto before = hooks->find("beforeTool"); before != hooks->end()) {
      for (auto& command : string_or_array(*before)) {
        set.hooks.before_tool.push_back(std::move(command));
      }
    }
    if (const auto after = hooks->find("afterTool"); after != hooks->end()) {
      for (auto& command : string_or_array(*after)) {
        set.hooks.after_tool.push_back(std::move(command));
      }
    }
  }
}

void load_path(const std::filesystem::path& path, Set& set) {
  std::error_code ec;
  if (std::filesystem::is_directory(path, ec)) {
    std::vector<std::filesystem::path> files;
    for (const auto& item : std::filesystem::directory_iterator(
             path, std::filesystem::directory_options::skip_permission_denied, ec)) {
      if (item.is_regular_file() && item.path().extension() == ".json") {
        files.push_back(item.path());
      }
    }
    std::sort(files.begin(), files.end());
    for (const auto& file : files) {
      load_file(file, set);
    }
    return;
  }
  if (std::filesystem::is_regular_file(path, ec)) {
    load_file(path, set);
    return;
  }
  set.warnings.push_back("扩展路径不存在: " + path.native());
}

class CommandTool final : public agent::Tool {
public:
  explicit CommandTool(ToolSpec spec) : spec_(std::move(spec)) {}

  [[nodiscard]] std::string_view name() const noexcept override { return spec_.name; }
  [[nodiscard]] std::string_view description() const noexcept override { return spec_.description; }
  [[nodiscard]] Json parameters() const override { return spec_.parameters; }

  agent::ToolResult execute(const Json& arguments, const agent::ToolContext& context) override {
    const std::string args_file = temp_path("pith-ext-args-");
    if (!write_json_file(args_file, arguments)) {
      return agent::ToolResult{"扩展工具无法写入参数文件", true, Json::object()};
    }
    const std::string command = "env PITH_TOOL_NAME=" + shell_quote(spec_.name) +
                                " PITH_TOOL_ARGS_FILE=" + shell_quote(args_file) + " bash -c " +
                                shell_quote(spec_.command);
    Json bash_args = Json{{"command", command}};
    if (spec_.timeout_seconds > 0) {
      bash_args["timeout"] = spec_.timeout_seconds;
    }
    tool::BashTool bash;
    agent::ToolResult result = bash.execute(bash_args, context);
    std::error_code ec;
    std::filesystem::remove(args_file, ec);
    return result;
  }

private:
  ToolSpec spec_;
};

agent::ToolResult run_hook(const std::string& command, std::string_view hook,
                           const std::string& tool, const Json& args, const Json* result,
                           const std::filesystem::path& cwd,
                           const tool::SandboxConfig& sandbox) {
  const std::string args_file = temp_path("pith-hook-args-");
  if (!write_json_file(args_file, args)) {
    return agent::ToolResult{"hook 无法写入参数文件", true, Json::object()};
  }
  std::string shell = "env PITH_HOOK=" + shell_quote(hook) +
                      " PITH_TOOL_NAME=" + shell_quote(tool) +
                      " PITH_TOOL_ARGS_FILE=" + shell_quote(args_file);
  std::string result_file;
  if (result != nullptr) {
    result_file = temp_path("pith-hook-result-");
    if (!write_json_file(result_file, *result)) {
      std::error_code ec;
      std::filesystem::remove(args_file, ec);
      return agent::ToolResult{"hook 无法写入结果文件", true, Json::object()};
    }
    shell += " PITH_TOOL_RESULT_FILE=" + shell_quote(result_file);
  }
  shell += " bash -c " + shell_quote(command);

  agent::ToolContext context;
  context.cwd = cwd;
  context.sandbox = sandbox;
  tool::BashTool bash;
  agent::ToolResult output = bash.execute(Json{{"command", shell}, {"timeout", 30}}, context);
  std::error_code ec;
  std::filesystem::remove(args_file, ec);
  if (!result_file.empty()) {
    std::filesystem::remove(result_file, ec);
  }
  return output;
}

} // namespace

Set load(const std::filesystem::path& agent_dir, const std::filesystem::path& cwd,
         const std::filesystem::path& project_dir, bool load_project,
         const std::vector<std::string>& explicit_paths, bool enabled) {
  Set set;
  const auto load_if_dir = [&](const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
      load_path(path, set);
    }
  };
  if (enabled) {
    if (!agent_dir.empty()) {
      load_if_dir(agent_dir / "extensions");
    }
    if (load_project && !cwd.empty()) {
      load_if_dir(project_dir / "extensions");
    }
  }
  for (const auto& path : explicit_paths) {
    std::filesystem::path resolved{path};
    if (resolved.is_relative() && !cwd.empty()) {
      resolved = cwd / resolved;
    }
    load_path(resolved, set);
  }
  return set;
}

std::shared_ptr<agent::Tool> make_tool(const ToolSpec& spec) {
  return std::make_shared<CommandTool>(spec);
}

BeforeToolHook make_before_hook(const HookSpecs& specs, const std::filesystem::path& cwd,
                                const tool::SandboxConfig& sandbox) {
  if (specs.before_tool.empty()) {
    return {};
  }
  const auto commands = specs.before_tool;
  return [commands, cwd, sandbox](const std::string& tool,
                                  const Json& args) -> std::optional<std::string> {
    for (const auto& command : commands) {
      const agent::ToolResult result =
          run_hook(command, "before_tool", tool, args, nullptr, cwd, sandbox);
      if (result.is_error) {
        const auto details = result.details;
        const auto exit_code = details.is_object() ? details.find("exitCode") : details.end();
        const bool denied =
            exit_code != details.end() && exit_code->is_number() && exit_code->get<int>() == 2;
        std::string reason = result.text;
        if (reason.empty()) {
          reason = denied ? "denied by extension hook" : "extension before_tool hook failed";
        }
        return reason;
      }
    }
    return std::nullopt;
  };
}

AfterToolHook make_after_hook(const HookSpecs& specs, const std::filesystem::path& cwd,
                              const tool::SandboxConfig& sandbox) {
  if (specs.after_tool.empty()) {
    return {};
  }
  const auto commands = specs.after_tool;
  return [commands, cwd, sandbox](const std::string& tool, const Json& args,
                                  const agent::ToolResult& result) {
    Json payload = Json::object();
    payload["tool"] = tool;
    payload["args"] = args;
    payload["result"] =
        Json{{"text", result.text}, {"isError", result.is_error}, {"details", result.details}};
    for (const auto& command : commands) {
      (void)run_hook(command, "after_tool", tool, args, &payload, cwd, sandbox);
    }
  };
}

} // namespace pi::extension
