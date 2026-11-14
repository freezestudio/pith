#pragma once

// provider 请求重试：408/409/429/5xx 与网络错误，尊重 Retry-After。

#include "provider/http.hpp"

#include <atomic>
#include <cstdint>

namespace pi::provider {

[[nodiscard]] bool is_retryable_response(const HttpResponse& response);

// attempt 从 0 开始；优先使用服务端 Retry-After，否则指数退避 + 抖动。
[[nodiscard]] std::int64_t retry_delay_ms(const HttpResponse& response, int attempt,
                                          std::int64_t max_delay_ms);

// 可被 cancel 打断的睡眠；返回 false 表示取消。
[[nodiscard]] bool sleep_with_cancel(std::int64_t delay_ms, const std::atomic_bool* cancel);

} // namespace pi::provider
