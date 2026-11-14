#pragma once

// token 估算：优先使用最近一条 assistant 的 provider usage，之后的消息按字符估算。
// 与 pi 的启发式一致：约 3.5 字符 / token。

#include "provider/types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pi::context {

inline constexpr double kCharsPerToken = 3.5;

struct ContextEstimate {
  std::int64_t tokens = 0;
  std::int64_t usage_tokens = 0;
  std::int64_t trailing_tokens = 0;
};

[[nodiscard]] std::int64_t estimate_text_tokens(std::string_view text);
[[nodiscard]] std::int64_t estimate_message_tokens(const provider::Json& message);
[[nodiscard]] std::int64_t estimate_messages_tokens(const std::vector<provider::Json>& messages);

// 包含 system prompt 与工具声明的整体上下文估算。
[[nodiscard]] ContextEstimate estimate_context_tokens(const std::vector<provider::Json>& messages,
                                                      std::string_view system,
                                                      const std::vector<provider::ToolSpec>& tools);

} // namespace pi::context
