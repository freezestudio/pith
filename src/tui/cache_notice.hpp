#pragma once

// prompt cache 命中下降提示（notices.cacheMisses）。纯函数，便于单测。

#include "provider/types.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace pi::tui {

struct CacheUsageSample {
  std::string provider;
  std::string model;
  // input + cacheRead + cacheWrite，即本次请求的完整 prompt。
  std::int64_t prompt_tokens = 0;
  std::int64_t cache_read_tokens = 0;

  [[nodiscard]] double hit_ratio() const;
};

// 从 assistant message 的 usage 提取采样；非 assistant 或缺 usage 返回 nullopt。
[[nodiscard]] std::optional<CacheUsageSample>
cache_usage_sample(const provider::Json& message);

// 同一模型下 prompt 规模相近、但缓存命中率显著下降时返回提示文本。
[[nodiscard]] std::optional<std::string> cache_miss_notice(const CacheUsageSample& previous,
                                                          const CacheUsageSample& current);

} // namespace pi::tui
