#pragma once

// AgentEvent → JSON 事件流（JSON / RPC 模式共用）。

#include "agent/types.hpp"

namespace pi::agent {

[[nodiscard]] Json agent_event_to_json(const AgentEvent& event);

} // namespace pi::agent
