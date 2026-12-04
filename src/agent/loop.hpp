#pragma once

// agent loop：把会话、provider、工具串成多轮执行。
//
// 语义对齐 pi：
//   - 每轮 = 一次 provider 请求 + 本轮工具执行；
//   - steering 在工具执行中途到达时不打断当前工具批，等批结束后追加在
//     assistant 消息之后，进入下一轮；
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
#include "agent/queue.hpp"
#include "agent/tool_runtime.hpp"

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
  // 供 UI/权限等待等阻塞点轮询：abort 后应尽快返回。
  [[nodiscard]] bool abort_requested() const { return abort_.load(std::memory_order_relaxed); }
  // 仅取消正在进行的自动重试等待（不中止整个任务）。
  void abort_retry();
  // 模型切换等场景：停止空闲预热，避免用旧模型/旧前缀继续续期。
  void cancel_cache_warming();
  [[nodiscard]] bool cache_warming_active() const { return cache_warmer_.active(); }
  // 缓存预热完成后回调（TUI 用于 notices.cacheWarming）；传空函数清除。
  using CacheWarmingObserver = std::function<void(const context::CacheWarmingOutcome&)>;
  void set_cache_warming_observer(CacheWarmingObserver observer);
  // abort 后再次运行前调用。
  void clear_abort();

  // 压缩上下文（可选自定义重点）。阻塞调用，供 TUI/RPC 手动触发。
  CompactionOutcome compact(std::string custom_instructions = "", AgentEventCallback on_event = {});

  // 当前上下文的 token 估算（含 system/tools）。
  [[nodiscard]] std::int64_t estimated_context_tokens() const;
  [[nodiscard]] bool is_compacting() const noexcept { return compacting_.load(); }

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
  // 把 options_.on_event 观察者与调用方回调合并。
  [[nodiscard]] AgentEventCallback observe(const AgentEventCallback& on_event) const;

  void append_user_message(const std::string& text, const AgentEventCallback& on_event,
                           const std::vector<Json>& images = {});
  Json append_tool_result(const provider::ToolCall& call, const ToolResult& result,
                          const AgentEventCallback& on_event);
  // 发送 agent_end，并带上当前活跃分支的消息快照（pi 的 agent_end.messages）。
  void emit_agent_end(const AgentEventCallback& on_event, const std::string& reason,
                      const std::string& error);
  // pi 在每次 run 开头发送 system 的 message_start/message_end。
  void emit_system_message(const AgentEventCallback& on_event);

  [[nodiscard]] std::vector<std::string> take_steering();
  [[nodiscard]] std::vector<std::string> take_follow_up();
  [[nodiscard]] bool has_steering();

  [[nodiscard]] CompactionOutcome compact_internal(const std::string& reason,
                                                   const std::string& custom_instructions,
                                                   const AgentEventCallback& on_event);
  [[nodiscard]] bool maybe_compact_threshold(const AgentEventCallback& on_event);
  void arm_cache_warmer(bool idle = true);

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

  Queue queue_;
  std::atomic_bool abort_{false};
  std::atomic_bool abort_retry_{false};
  std::atomic_bool running_{false};
  std::atomic_bool compacting_{false};
  mutable std::atomic<std::int64_t> cached_context_tokens_{0};
  ToolRuntime tool_runtime_;
  mutable std::mutex cache_observer_mutex_;
  CacheWarmingObserver cache_warming_observer_;
};

} // namespace pi::agent
