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
#include "provider/types.hpp"
#include "session/store.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "agent/types.hpp"

namespace pi::agent {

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
