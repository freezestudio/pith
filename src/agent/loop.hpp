#pragma once

// agent loop：把会话、provider、工具串成多轮执行。
//
// 语义对齐 pi：
//   - 每轮 = 一次 provider 请求 + 本轮工具执行；
//   - steering 在工具执行中途到达时，中断剩余工具，追加在 assistant
//     消息之后，进入下一轮；
//   - follow-up 只在 agent 自然结束（无工具调用）后追加；
//   - abort 立即中断请求/工具，未消费的排队消息通过 RunResult 退回；
//   - 所有消息都写入 session（JSONL），append-only。
//
// steer()/follow_up()/abort() 可从其他线程调用。

#include "agent/permission.hpp"
#include "tool_api/tool.hpp"
#include "context/cache_warmer.hpp"
#include "context/compaction.hpp"
#include "provider/provider.hpp"
#include "session/store.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pi::agent {

struct AgentEvent {
  enum class Kind {
    AgentStart,
    TurnStart,
    MessageStart,
    MessageDelta,
    MessageEnd,
    ToolStart,
    ToolUpdate,
    ToolEnd,
    CompactionStart,
    CompactionEnd,
    AutoRetryStart,
    AutoRetryEnd,
    AgentEnd,
  };

  Kind kind = Kind::AgentStart;
  int turn = 0;
  // MessageDelta 的通道：text / thinking / tool
  std::string channel;
  std::string text;
  // MessageStart / MessageEnd 的完整消息
  Json message = Json::object();
  // ToolStart / ToolEnd
  std::string tool_call_id;
  std::string tool_name;
  Json tool_arguments = Json::object();
  Json tool_message = Json::object();
  // AgentEnd
  std::string reason;
  std::string error;
  // AutoRetryStart / AutoRetryEnd
  int retry_attempt = 0;
  std::int64_t retry_delay_ms = 0;
  // CompactionStart / CompactionEnd
  std::string summary;
  std::string first_kept_entry_id;
  std::int64_t tokens_before = 0;
  std::int64_t tokens_after = 0;
  Json usage = Json::object();
  bool aborted = false;
};

using AgentEventCallback = std::function<void(const AgentEvent&)>;

struct AgentOptions {
  std::string system;
  bool thinking = true;
  std::string effort = "high";
  // 用户选择的原始 thinking 级别（用于状态栏/RPC），effort 为 provider 映射值。
  std::string thinking_level = "high";
  std::int64_t max_tokens = 0;
  // 0 表示不限制轮数；正数在达到上限后以 error 结束。
  int max_turns = 0;
  // 工具批次执行方式；实际上只有整批工具都声明 Parallel 时才会并发。
  ToolExecutionMode tool_execution = ToolExecutionMode::Parallel;
  // 工具的工作目录；空表示进程当前目录。
  std::filesystem::path cwd;
  // workspace 写入边界 / bash 沙箱。
  tool::SandboxConfig sandbox;
  // 当前模型是否支持图片输入。
  bool supports_images = false;
  // 当前模型单价（USD / 百万 token）；用于写入 assistant usage.cost。
  provider::CostRates cost_rates;
  // prompt cache：请求级保留档位、TTL 与空闲预热策略。
  provider::CacheRetention cache_retention = provider::CacheRetention::None;
  std::int64_t cache_ttl_ms = 0;
  context::CacheWarmingSettings cache_warming;
  // provider 内部重试耗尽后的 agent 级自动重试。
  bool auto_retry = true;
  int auto_retry_max = 3;
  std::int64_t auto_retry_base_ms = 1000;
  std::int64_t auto_retry_max_delay_ms = 30000;
  context::CompactionSettings compaction;
  // 工具权限策略；ask 由 confirm_tool 交互确认。
  PermissionPolicy permission;
  using ToolConfirmCallback =
      std::function<bool(const std::string& tool, const Json& arguments, const std::string& reason,
                         const std::atomic_bool* abort)>;
  ToolConfirmCallback confirm_tool;
  // 扩展 hooks：返回非空字符串表示拒绝该工具调用。
  std::function<std::optional<std::string>(const std::string& tool, const Json& args)> before_tool;
  std::function<void(const std::string& tool, const Json& args, const ToolResult& result)>
      after_tool;
  // 工具集合（active set）变化后回调；由 CLI 用于写入会话 system 补丁。
  std::function<void()> on_tools_changed;
};

struct CompactionOutcome {
  bool compacted = false;
  bool aborted = false;
  std::string error;
  std::string summary;
  std::string first_kept_entry_id;
  std::int64_t tokens_before = 0;
  std::int64_t tokens_after = 0;
  Json usage = Json::object();
};

struct RunResult {
  bool completed = false;
  bool aborted = false;
  std::string error;
  int turns = 0;
  // abort 时未消费的排队消息，交还给调用方。
  std::vector<std::string> pending_steering;
  std::vector<std::string> pending_follow_up;
};

struct QueuedMessages {
  std::vector<std::string> steering;
  std::vector<std::string> follow_up;
};

// 排队消息在下一轮/下一段时的取用方式。
enum class QueueMode { All, OneAtATime };

// settings.steeringMode / followUpMode → QueueMode；空值按 pi 默认逐条。
[[nodiscard]] QueueMode queue_mode_from_string(std::string_view value);

class AgentLoop {
public:
  AgentLoop(provider::Provider& provider, session::Session& session, ToolRegistry& tools,
            AgentOptions options = {});

  AgentLoop(const AgentLoop&) = delete;
  AgentLoop& operator=(const AgentLoop&) = delete;

  // 追加一条用户消息并运行到结束。
  RunResult run(std::string user_text, AgentEventCallback on_event = {},
                const std::vector<Json>& images = {});

  // 不追加用户消息，直接从当前活跃分支继续（用于重试/恢复）。
  RunResult continue_run(AgentEventCallback on_event = {});

  // 线程安全：agent 工作中提交。
  void steer(std::string text);
  void follow_up(std::string text);
  void abort();
  // 仅取消正在进行的自动重试等待（不中止整个任务）。
  void abort_retry();
  // 模型切换等场景：停止空闲预热，避免用旧模型/旧前缀继续续期。
  void cancel_cache_warming();
  // abort 后再次运行前调用。
  void clear_abort();

  // 压缩上下文（可选自定义重点）。阻塞调用，供 TUI/RPC 手动触发。
  CompactionOutcome compact(std::string custom_instructions = "", AgentEventCallback on_event = {});

  // 当前上下文的 token 估算（含 system/tools）。
  [[nodiscard]] std::int64_t estimated_context_tokens() const;

  // 清空排队消息并返回（RPC clear_queue）。
  [[nodiscard]] QueuedMessages clear_queue();
  [[nodiscard]] std::size_t queued_count() const;

  // 一次取全部，或一次只取一条（RPC set_steering_mode / set_follow_up_mode）。
  void set_steering_mode(QueueMode mode);
  void set_follow_up_mode(QueueMode mode);
  [[nodiscard]] QueueMode steering_mode() const;
  [[nodiscard]] QueueMode follow_up_mode() const;

  [[nodiscard]] const AgentOptions& options() const noexcept { return options_; }
  [[nodiscard]] AgentOptions& options() noexcept { return options_; }

private:
  RunResult run_loop(const AgentEventCallback& on_event);
  [[nodiscard]] provider::ChatRequest build_request() const;

  void append_user_message(const std::string& text, const AgentEventCallback& on_event,
                           const std::vector<Json>& images = {});
  void append_tool_result(const provider::ToolCall& call, const ToolResult& result,
                          const AgentEventCallback& on_event);
  [[nodiscard]] ToolResult execute_tool(const provider::ToolCall& call, const Json& arguments,
                                        const ToolContext& context,
                                        const ToolUpdateCallback& on_update = {});
  // 工具内部再调工具；记录写入父 toolResult 的 nestedCalls。
  [[nodiscard]] ToolResult execute_nested_tool(const std::string& name, const Json& arguments,
                                               const ToolUpdateCallback& on_update);

  // 一批 tool call 的执行入口；内部按 execution_mode 选择串行/并发。
  void execute_tool_batch(const std::vector<provider::ToolCall>& calls, const ToolContext& context,
                          int turn, const AgentEventCallback& on_event);
  void execute_tool_batch_sequential(const std::vector<provider::ToolCall>& calls,
                                     const ToolContext& context, int turn,
                                     const AgentEventCallback& on_event);
  void execute_tool_batch_parallel(const std::vector<provider::ToolCall>& calls,
                                   const ToolContext& context, int turn,
                                   const AgentEventCallback& on_event);
  void emit_tool_start(const provider::ToolCall& call, const Json& arguments, int turn,
                       const AgentEventCallback& on_event);
  // 批内剩余的 call 因 abort/steering 未执行，补错误结果。
  void skip_remaining_tools(const std::vector<provider::ToolCall>& calls, std::size_t from,
                            const std::string& reason, const AgentEventCallback& on_event);

  [[nodiscard]] std::vector<std::string> take_steering();
  [[nodiscard]] std::vector<std::string> take_follow_up();
  [[nodiscard]] bool has_steering();

  [[nodiscard]] CompactionOutcome compact_internal(const std::string& reason,
                                                   const std::string& custom_instructions,
                                                   const AgentEventCallback& on_event);
  [[nodiscard]] bool maybe_compact_threshold(const AgentEventCallback& on_event);
  void arm_cache_warmer();
  [[nodiscard]] bool tool_denied_by_permission(const std::string& tool, const Json& arguments,
                                               std::string& reason);

  provider::Provider& provider_;
  session::Session& session_;
  ToolRegistry& tools_;
  AgentOptions options_;
  context::CacheWarmer cache_warmer_;
  // 最近一次成功请求的前缀与 prompt 大小，用于空闲 cache warming。
  std::optional<provider::ChatRequest> cache_request_;
  std::int64_t cache_prompt_tokens_ = 0;
  std::string cache_provider_;
  std::string cache_model_;

  mutable std::mutex mutex_;
  std::vector<std::string> steering_;
  std::vector<std::string> follow_up_;
  QueueMode steering_mode_ = QueueMode::All;
  QueueMode follow_up_mode_ = QueueMode::All;
  std::atomic_bool abort_{false};
  std::atomic_bool abort_retry_{false};
  std::atomic_bool running_{false};
  mutable std::atomic<std::int64_t> cached_context_tokens_{0};
};

} // namespace pi::agent
