#pragma once

// AgentEvent → JSON 事件流（JSON / RPC 模式共用）。

#include "agent/types.hpp"

#include <string_view>

namespace pi::agent {

[[nodiscard]] Json agent_event_to_json(const AgentEvent& event);

// JSON 模式开头的会话元数据记录（pi 的 session 事件）。
[[nodiscard]] Json session_event_to_json(int version, std::string_view id,
                                         std::string_view timestamp, std::string_view cwd);

// agent 收尾标记；RPC 已有同名事件，JSON 模式在 agent_end 后补一条。
[[nodiscard]] Json agent_settled_event_to_json(bool aborted, std::string_view error = {});

} // namespace pi::agent
