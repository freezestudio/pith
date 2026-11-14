#pragma once

// 运行期装配：会话 + provider + 工具 + agent 选项。
// print / json / rpc 三种模式共用，避免各自重复解析参数。

#include "agent/loop.hpp"
#include "cli/args.hpp"
#include "context/resources.hpp"
#include "mcp/client.hpp"
#include "provider/models.hpp"
#include "provider/provider.hpp"
#include "session/store.hpp"
#include "tool/builtin.hpp"

#include <filesystem>
#include <memory>
#include <optional>

namespace pi::cli {

struct Runtime {
  std::filesystem::path cwd;
  std::filesystem::path session_path;
  provider::ModelInfo model;
  std::string api;
  context::Resources resources;
  std::shared_ptr<mcp::Manager> mcp;
  std::unique_ptr<session::Session> session;
  std::unique_ptr<provider::Provider> provider;
  std::unique_ptr<agent::ToolRegistry> tools;
  agent::AgentOptions agent_options;
};

// 失败时打印 stderr，设置 exit_code 并返回 nullopt。
[[nodiscard]] std::optional<Runtime> build_runtime(const Options& options, int& exit_code);

} // namespace pi::cli
