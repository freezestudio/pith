#pragma once

// 运行期装配：会话 + provider + 工具 + agent 选项。
// print / json / rpc 三种模式共用，避免各自重复解析参数。

#include "agent/loop.hpp"
#include "cli/args.hpp"
#include "context/prompt.hpp"
#include "context/resources.hpp"
#include "context/settings.hpp"
#include "mcp/client.hpp"
#include "provider/models.hpp"
#include "provider/provider.hpp"
#include "provider/relay.hpp"
#include "session/store.hpp"
#include "tool/builtin.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace pi::cli {

struct Runtime {
  Runtime() = default;
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;
  Runtime(Runtime&&) noexcept = default;
  Runtime& operator=(Runtime&&) noexcept = default;
  ~Runtime();

  std::filesystem::path cwd;
  std::filesystem::path session_path;
  std::filesystem::path agent_dir;
  bool cleanup_session = false;
  provider::ModelInfo model;
  std::string api;
  provider::ModelRegistry registry;
  // Ctrl+P 循环集合；--models 为空时包含注册表全部模型。
  std::vector<const provider::ModelInfo*> model_cycle;
  Options options;
  context::Resources resources;
  context::Settings settings;
  bool project_trusted = true;
  bool project_has_local_resources = false;
  context::Prompt prompt;
  std::vector<provider::ToolSpec> tool_specs;
  std::vector<std::filesystem::path> context_files;
  std::shared_ptr<mcp::Manager> mcp;
  std::unique_ptr<session::Session> session;
  std::shared_ptr<provider::RelayProvider> provider;
  std::unique_ptr<agent::ToolRegistry> tools;
  agent::AgentOptions agent_options;

  // 热切换模型：替换 relay 内部 provider、更新 agent options 与会话 model_change。
  bool switch_model(const std::string& pattern, const std::string& provider_filter,
                    agent::AgentOptions& agent_options, provider::ModelInfo& selected,
                    std::string& error);
};

// 失败时打印 stderr，设置 exit_code 并返回 nullopt。
[[nodiscard]] std::optional<Runtime> build_runtime(const Options& options, int& exit_code);

} // namespace pi::cli
