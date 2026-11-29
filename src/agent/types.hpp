#pragma once

// agent 公共类型：事件、选项、运行结果与队列模式。
//
// 前端/RPC/插件只需要这些类型，不需要包含整个 AgentLoop。

#include "agent/permission.hpp"
#include "base/image_resize.hpp"
#include "context/cache_warmer.hpp"
#include "context/compaction.hpp"
#include "provider/types.hpp"
#include "tool_api/tool.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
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
    TurnEnd,
    AgentEnd,
  };

  Kind kind = Kind::AgentStart;
  int turn = 0;
  // MessageDelta 的通道：text / thinking / tool
  std::string channel;
  // delta 生命周期：start / delta / end（对齐 pi 的 *MessageEvent）。
  std::string phase = "delta";
  std::string text;
  // MessageStart / MessageEnd 的完整消息
  Json message = Json::object();
  // ToolStart / ToolEnd
  std::string tool_call_id;
  std::string tool_name;
  Json tool_arguments = Json::object();
  Json tool_message = Json::object();
  // TurnEnd：本轮 assistant 消息与工具结果（pi 的 turn_end 形状）。
  Json tool_results = Json::array();
  // AgentEnd：完整消息快照（pi 的 agent_end.messages）。
  Json messages = Json::array();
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
  // 当前模型是否支持 reasoning（用于 provider 的 thinking 开关）。
  bool model_reasoning = false;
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
  // 模型声明的图片缩放限制（inputLimits.images.resize）。
  base::ImageResizeLimits image_resize;
  // 元数据：当前 provider/model，供 before_provider_request 等钩子使用。
  std::string provider;
  std::string model;
  // 当前模型单价（USD / 百万 token）；用于写入 assistant usage.cost。
  provider::CostRates cost_rates;
  // prompt cache：请求级保留档位、TTL 与空闲预热策略。
  provider::CacheRetention cache_retention = provider::CacheRetention::None;
  std::int64_t cache_ttl_ms = 0;
  context::CacheWarmingSettings cache_warming;
  // provider 内部重试耗尽后的 agent 级自动重试。
  bool auto_retry = true;
  int auto_retry_max = 3;
  // provider 层已配置的重试次数；agent 层按总预算扣减，避免两层叠加。
  // 直接构造 AgentLoop（测试/嵌入）时保持 0，语义为“provider 不重试”。
  int provider_retry_max = 0;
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
  // 可修改参数的拦截；返回非空表示拒绝。
  std::function<std::optional<std::string>(const std::string& tool, Json& args)> intercept_tool;
  std::function<void(const std::string& tool, const Json& args, const ToolResult& result)>
      after_tool;
  // 工具集合（active set）变化后回调；由 CLI 用于写入会话 system 补丁。
  std::function<void()> on_tools_changed;
  // 发送 provider 请求前的可修改钩子（插件 before_provider_request）。
  std::function<void(provider::ChatRequest&)> before_provider_request;
  // 发送前的请求头改写（插件 before_provider_headers）。
  std::function<void(std::vector<std::string>&)> before_provider_headers;
  // 用户输入改写/拒绝（插件 input），在 before_agent_start 之前执行。
  std::function<std::optional<std::string>(const std::string& text)> input;
  // 运行开始前改写/拒绝用户输入（插件 before_agent_start）。
  // 返回 nullopt 表示拒绝；返回字符串表示最终 prompt。
  std::function<std::optional<std::string>(const std::string& prompt)> before_agent_start;
  // 每次 LLM 请求前修改消息列表（插件 context，pi 语义：不含 system）。
  std::function<void(std::vector<Json>&)> context_hook;
  // provider 流事件的只读观察者（插件 provider_stream_event）。
  std::function<void(const provider::ProviderStreamInfo&, const provider::StreamEvent&)>
      on_provider_stream_event;
  // 全局事件观察者（插件/遥测）；不替代调用方传入的事件回调。
  std::function<void(const AgentEvent&)> on_event;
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


} // namespace pi::agent
