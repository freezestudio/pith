#pragma once

// 运行期装配：会话 + provider + 工具 + agent 选项。
// print / json / rpc 三种模式共用，避免各自重复解析参数。

#include "agent/loop.hpp"
#include "config/options.hpp"
#include "context/prompt.hpp"
#include "context/resources.hpp"
#include "context/settings.hpp"
#include "mcp/client.hpp"
#include "plugin/host.hpp"
#include "provider/models.hpp"
#include "provider/provider.hpp"
#include "provider/relay.hpp"
#include "session/store.hpp"
#include "tool/builtin.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <memory>
#include <optional>
#include <vector>

namespace pi::runtime {

using config::Options;

// 插件钩子实时观察者（RPC debug 流使用）；跨线程安全。
struct PluginHookSink {
  std::mutex mutex;
  std::function<void(const provider::Json&)> callback;
};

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
  // 项目级 pith 资源目录（默认 <cwd>/.pith；--compat-pi 时为 .pi）。
  std::filesystem::path project_dir;
  // --inherit-pi-resources 时的只读回退目录。
  std::filesystem::path inherit_agent_dir;
  std::filesystem::path inherit_project_dir;
  bool inherit_pi_resources = false;
  bool cleanup_session = false;
  provider::ModelInfo model;
  std::string api;
  provider::ModelRegistry registry;
  // models.json 加载诊断（stderr 已打印；RPC get_state 也以结构化字段返回）。
  std::vector<provider::ModelDiagnostic> model_diagnostics;
  // Ctrl+P 循环集合；--models 为空时包含注册表全部模型。
  std::vector<const provider::ModelInfo*> model_cycle;
  Options options;
  context::Resources resources;
  // 插件 resources_discover 提供的额外主题目录。
  std::vector<std::string> theme_paths;
  context::Settings settings;
  bool project_trusted = true;
  bool project_has_local_resources = false;
  // 是否由 CLI（--approve/--no-approve）显式指定。
  bool project_trust_explicit = false;
  // trust.json 中是否已有明确决策。
  bool project_trust_known = false;
  context::Prompt prompt;
  std::vector<provider::ToolSpec> tool_specs;
  std::vector<std::filesystem::path> context_files;
  std::shared_ptr<mcp::Manager> mcp;
  std::shared_ptr<plugin::Manager> plugins;
  std::shared_ptr<PluginHookSink> plugin_hook_sink;
  std::unique_ptr<session::Session> session;
  std::shared_ptr<provider::RelayProvider> provider;
  // Anthropic message threads：同一 Runtime/会话共享的前缀状态。
  std::shared_ptr<provider::ThreadState> thread_state;
  std::unique_ptr<agent::ToolRegistry> tools;
  agent::AgentOptions agent_options;

  // 插件状态快照（RPC/诊断）；含清单、签名、最近钩子与丢弃计数。
  [[nodiscard]] provider::Json plugin_status() const;
  // 实时钩子观察者；传空函数清空。JSON 字段见 plugin::hook_record_json。
  void set_plugin_hook_observer(std::function<void(const provider::Json&)> observer);

  // 热切换模型：替换 relay 内部 provider、更新 agent options 与会话 model_change。
  [[nodiscard]] Result<provider::ModelInfo>
  switch_model(const std::string& pattern, const std::string& provider_filter,
               agent::AgentOptions& agent_options, const std::string& source = "set");
};

// 失败时打印 stderr，设置 exit_code 并返回 nullopt。
[[nodiscard]] std::optional<Runtime> build_runtime(const Options& options, int& exit_code);

} // namespace pi::runtime
