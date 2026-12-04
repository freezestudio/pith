#pragma once

// RPC 模式：JSONL 双向控制（stdin 命令 / stdout 响应与事件）。
//
// 与 pi 的 RPC 协议对齐的子集：
//   prompt / steer / follow_up / abort / clear_queue /
//   get_state / get_messages / get_last_assistant_text / get_session_stats
// 未实现的命令返回 success=false（error: Unsupported command），而不是静默忽略。
//
// stdout 只写协议记录；诊断信息走 stderr。

#include "agent/loop.hpp"
#include "base/error.hpp"
#include "context/resources.hpp"
#include "provider/models.hpp"
#include "session/store.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <mutex>
#include <string>
#include <thread>

namespace pi::rpc {

struct ModelControl {
  std::function<bool(const std::string& pattern, const std::string& provider,
                     agent::AgentOptions& options, provider::ModelInfo& selected,
                     std::string& error)>
      switch_model;
  std::function<std::vector<provider::ModelInfo>()> list_models;
  // 按 delta 在 --models 集合中循环；成功时返回新模型。
  std::function<bool(int delta, agent::AgentOptions& options, provider::ModelInfo& selected,
                     std::string& error)>
      cycle_model;
};

struct BashControl {
  std::function<agent::ToolResult(const std::string& command, const std::atomic_bool* cancel)> run;
};

struct SessionControl {
  // 新会话创建后写入 system/model/thinking entry。
  std::function<void(session::Session&)> seed_new;
  // 会话生命周期事件（session_new / switch / fork / clone）。
  std::function<void(std::string_view event, const agent::Json& payload)> notify;
  // 会话前置事件拦截；返回 nullopt 表示插件取消（error 为原因）。
  std::function<std::optional<agent::Json>(std::string_view event, const agent::Json& payload,
                                           std::string& error)>
      intercept;
};

struct PluginControl {
  // 返回插件状态快照（plugins/hooks/droppedEvents）。
  std::function<agent::Json()> snapshot;
  // 插件命令列表与执行（/name）。
  std::function<agent::Json()> commands;
  std::function<std::optional<agent::Json>(std::string_view name, std::string_view arguments)>
      execute_command;
};

struct Meta {
  std::string cwd;
  std::string session_file;
  std::string session_id;
  std::string provider;
  std::string model;
  // 人类可读模型名；为空时回退到 model id。
  std::string model_name;
  std::string base_url;
  // openai-completions / anthropic-messages
  std::string api;
  // off / low / high / max
  std::string thinking_level;
  std::int64_t context_window = 0;
  std::int64_t max_tokens = 0;
  bool reasoning = false;
  bool image_input = false;
  std::string sandbox;
  // models.json 等启动期诊断；get_state 以结构化字段返回（pith 扩展）。
  agent::Json diagnostics = agent::Json::array();
};

class Server {
public:
  Server(agent::AgentLoop& loop, session::Session& session, context::Resources resources,
         ModelControl model_control, BashControl bash_control, SessionControl session_control,
         PluginControl plugin_control, Meta meta, std::istream& input, std::ostream& output);
  ~Server();

  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  // 读到 stdin EOF 后中止在跑的任务并等待收尾。
  int serve();

  // 插件 UI 请求：发送 extension_ui_request 并等待 extension_ui_response。
  [[nodiscard]] Result<agent::Json> handle_ui_request(const agent::Json& request);

  // 实时插件钩子通知：{"type":"plugin_hook","payload":...}。
  void notify_plugin_hook(const agent::Json& payload);

private:
  void handle_line(const std::string& line);
  void handle_command(const agent::Json& command, const std::string& id, const std::string& type);

  void cmd_prompt(const agent::Json& command, const std::string& id);
  void cmd_steer(const agent::Json& command, const std::string& id, bool follow_up);
  void cmd_abort(const std::string& id);
  void cmd_clear_queue(const std::string& id);
  void cmd_get_state(const std::string& id);
  void cmd_get_messages(const std::string& id);
  void cmd_get_last_assistant_text(const std::string& id);
  void cmd_get_session_stats(const std::string& id);
  void cmd_get_entries(const agent::Json& command, const std::string& id);
  void cmd_get_tree(const std::string& id);
  void cmd_compact(const agent::Json& command, const std::string& id);
  void cmd_set_auto_compaction(const agent::Json& command, const std::string& id);
  void cmd_set_model(const agent::Json& command, const std::string& id);
  void cmd_set_session_name(const agent::Json& command, const std::string& id);
  void cmd_get_available_models(const std::string& id);
  void cmd_cycle_model(const std::string& id);
  void cmd_set_thinking_level(const agent::Json& command, const std::string& id);
  void cmd_cycle_thinking_level(const std::string& id);
  void cmd_get_available_thinking_levels(const std::string& id);
  void cmd_set_auto_retry(const agent::Json& command, const std::string& id);
  void cmd_abort_retry(const std::string& id);
  void cmd_set_steering_mode(const agent::Json& command, const std::string& id);
  void cmd_set_follow_up_mode(const agent::Json& command, const std::string& id);
  void cmd_get_commands(const std::string& id);
  void cmd_get_plugins(const std::string& id);
  void cmd_permission_response(const agent::Json& command, const std::string& id);
  void cmd_extension_ui_response(const agent::Json& command, const std::string& id);
  void notify_session(std::string_view event, agent::Json payload);
  // 拦截 session_before_*；返回 nullopt 表示取消，error 带原因。
  [[nodiscard]] std::optional<agent::Json>
  intercept_session(std::string_view event, agent::Json payload, std::string& error);
  [[nodiscard]] bool request_permission(const std::string& tool, const agent::Json& args,
                                        const std::string& reason, const std::atomic_bool* abort);
  [[nodiscard]] std::vector<std::string> available_thinking_levels() const;
  [[nodiscard]] bool apply_thinking_level(const std::string& level);
  void cmd_bash(const agent::Json& command, const std::string& id);
  void cmd_abort_bash(const std::string& id);
  void cmd_export_html(const agent::Json& command, const std::string& id);
  void cmd_new_session(const std::string& id);
  void cmd_clone(const std::string& id);
  void cmd_fork(const agent::Json& command, const std::string& id);
  void cmd_switch_session(const agent::Json& command, const std::string& id);
  void cmd_get_fork_messages(const std::string& id);
  void refresh_meta_session();
  [[nodiscard]] std::filesystem::path new_session_file() const;

  void start_worker(std::string message);
  void run_worker(std::string message);
  void shutdown();

  [[nodiscard]] agent::Json model_object() const;

  void write(agent::Json record);
  void respond(const std::string& id, const std::string& command, agent::Json data);
  void respond_error(const std::string& id, const std::string& command, const std::string& error);

  agent::AgentLoop& loop_;
  session::Session& session_;
  context::Resources resources_;
  ModelControl model_control_;
  BashControl bash_control_;
  SessionControl session_control_;
  PluginControl plugin_control_;
  Meta meta_;
  std::istream& input_;
  std::ostream& output_;

  std::mutex write_mutex_;
  std::mutex state_mutex_;
  std::mutex permission_mutex_;
  std::condition_variable permission_cv_;
  std::string permission_id_;
  bool permission_pending_ = false;
  bool permission_answer_ = false;
  std::uint64_t next_permission_id_ = 0;
  std::mutex ui_mutex_;
  std::condition_variable ui_cv_;
  std::string ui_id_;
  bool ui_pending_ = false;
  Result<agent::Json> ui_answer_ = agent::Json::object();
  std::uint64_t next_ui_id_ = 0;
  std::condition_variable idle_cv_;
  std::atomic_bool busy_{false};
  std::thread worker_;
  std::atomic_bool bash_busy_{false};
  std::atomic_bool bash_abort_{false};
  std::thread bash_worker_;
};

} // namespace pi::rpc
