#pragma once

// ChatRequest 的 JSON 视图：用于插件 before_provider_request 钩子。
//
// 只序列化协议中立字段；provider 专属编码仍由各后端完成。

#include "provider/types.hpp"

namespace pi::provider {

[[nodiscard]] Json chat_request_to_json(const ChatRequest& request);

// 把插件返回的 JSON 合并回请求；非法/缺失字段保持原值。
void apply_chat_request_json(const Json& payload, ChatRequest& request);

} // namespace pi::provider
