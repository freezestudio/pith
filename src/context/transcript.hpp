#pragma once

// 把提示词状态写入 JSONL 会话：model_change / thinking_level_change / system 消息。
//
// 结构对齐 pi：system 消息带 content("")、sections、toolsAdded 与 epoch ms 时间戳；
// 后续变化以“按名覆盖 section”的补丁消息追加，旧 entry 永久保留。

#include "context/prompt.hpp"
#include "session/store.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace pi::context {

// 仅当 provider/model/thinking 与最近记录不同时追加 entry。
void ensure_selection(session::Session& session, std::string_view provider, std::string_view model,
                      std::string_view thinking_level);

// 首次写入完整 system 消息；已有 system 消息时只追加有变化的 sections/tools。
void ensure_system_prompt(session::Session& session, const Prompt& prompt,
                          const std::vector<provider::ToolSpec>& tools);

// 会话中已记录为“当前生效”的工具名（用于恢复 deferred 工具激活状态）。
[[nodiscard]] std::vector<std::string> session_tool_names(const session::Session& session);

} // namespace pi::context
