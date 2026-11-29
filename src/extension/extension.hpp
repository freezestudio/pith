#pragma once

// 轻量扩展系统：JSON 清单定义自定义工具、斜杠命令与 tool hooks。
//
// 与原生 pi 的 TS 扩展不同，这里用外部命令实现，便于 C++ harness 直接集成。

#include "tool_api/tool.hpp"
#include "tool_api/sandbox.hpp"
#include "provider/types.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pi::extension {

struct ToolSpec {
  std::string name;
  std::string description;
  provider::Json parameters = provider::Json::object();
  std::string command;
  int timeout_seconds = 0;
};

struct CommandSpec {
  std::string name;
  std::string description;
  std::string body;
};

struct HookSpecs {
  std::vector<std::string> before_tool;
  std::vector<std::string> after_tool;
};

struct Set {
  std::vector<ToolSpec> tools;
  std::vector<CommandSpec> commands;
  HookSpecs hooks;
  std::vector<std::string> warnings;
};

// 目录来源：<agent>/extensions、<project-dir>/extensions（需 load_project）与显式路径。
[[nodiscard]] Set load(const std::filesystem::path& agent_dir, const std::filesystem::path& cwd,
                       const std::filesystem::path& project_dir, bool load_project,
                       const std::vector<std::string>& explicit_paths, bool enabled);

[[nodiscard]] std::shared_ptr<agent::Tool> make_tool(const ToolSpec& spec);

using BeforeToolHook =
    std::function<std::optional<std::string>(const std::string& tool, const provider::Json& args)>;
using AfterToolHook = std::function<void(const std::string& tool, const provider::Json& args,
                                         const agent::ToolResult& result)>;

[[nodiscard]] BeforeToolHook make_before_hook(const HookSpecs& specs,
                                              const std::filesystem::path& cwd,
                                              const tool::SandboxConfig& sandbox = {});
[[nodiscard]] AfterToolHook make_after_hook(const HookSpecs& specs,
                                            const std::filesystem::path& cwd,
                                            const tool::SandboxConfig& sandbox = {});

} // namespace pi::extension
