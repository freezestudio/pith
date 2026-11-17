#pragma once

// 工具执行器：权限、hook、并行/串行、嵌套调用与 nestedCalls 记录。
//
// 从 AgentLoop 抽出，便于单独测试；会话写入与事件结束仍由 AgentLoop 负责。

#include "agent/types.hpp"
#include "tool_api/tool.hpp"

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace pi::agent {

class ToolRuntime {
public:
  using AppendResult =
      std::function<void(const provider::ToolCall& call, const ToolResult& result)>;
  using InterruptCheck = std::function<bool()>;

  ToolRuntime(ToolRegistry& tools, AgentOptions& options, std::atomic_bool& abort);

  // 执行一批模型发出的 tool call。append_result 负责写 session + 发 ToolEnd。
  void execute_batch(const std::vector<provider::ToolCall>& calls, const ToolContext& context,
                     int turn, const AgentEventCallback& on_event,
                     const AppendResult& append_result, InterruptCheck steering_waiting);

  // 执行单个 tool call（含嵌套调用记录）。
  [[nodiscard]] ToolResult execute_tool(const provider::ToolCall& call, const Json& arguments,
                                        const ToolContext& context,
                                        const ToolUpdateCallback& on_update = {});

private:
  void execute_batch_sequential(const std::vector<provider::ToolCall>& calls,
                                const ToolContext& context, int turn,
                                const AgentEventCallback& on_event);
  void execute_batch_parallel(const std::vector<provider::ToolCall>& calls,
                              const ToolContext& context, int turn,
                              const AgentEventCallback& on_event);
  [[nodiscard]] ToolResult execute_nested_tool(const std::string& name, const Json& arguments,
                                               const ToolUpdateCallback& on_update);
  [[nodiscard]] bool tool_denied_by_permission(const std::string& tool, const Json& arguments,
                                               std::string& reason);
  void emit_tool_start(const provider::ToolCall& call, const Json& arguments, int turn,
                       const AgentEventCallback& on_event);
  void skip_remaining_tools(const std::vector<provider::ToolCall>& calls, std::size_t from,
                            const std::string& reason, const AgentEventCallback& on_event);

  ToolRegistry& tools_;
  AgentOptions& options_;
  std::atomic_bool& abort_;
  // 仅在 execute_batch 期间有效。
  AppendResult append_result_;
  InterruptCheck steering_waiting_;
};

} // namespace pi::agent
