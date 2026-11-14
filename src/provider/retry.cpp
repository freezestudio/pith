#include "provider/retry.hpp"

#include <algorithm>
#include <chrono>
#include <random>
#include <thread>

namespace pi::provider {

bool is_retryable_response(const HttpResponse& response) {
  if (response.delivered) {
    return false;
  }
  if (response.status == 408 || response.status == 409 || response.status == 429 ||
      response.status >= 500) {
    return true;
  }
  if (response.status == 0 && !response.error.empty() && response.error != "aborted") {
    return true;
  }
  return false;
}

std::int64_t retry_delay_ms(const HttpResponse& response, int attempt, std::int64_t max_delay_ms) {
  if (response.retry_after_ms) {
    return std::min(*response.retry_after_ms, max_delay_ms);
  }
  const std::int64_t base = 500;
  const std::int64_t exponential = base * (std::int64_t{1} << std::min(attempt, 5));
  const std::int64_t capped = std::min<std::int64_t>(exponential, 8000);
  static thread_local std::mt19937 rng{std::random_device{}()};
  std::uniform_real_distribution<double> jitter(0.75, 1.0);
  return std::min<std::int64_t>(static_cast<std::int64_t>(capped * jitter(rng)), max_delay_ms);
}

bool sleep_with_cancel(std::int64_t delay_ms, const std::atomic_bool* cancel) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (cancel != nullptr && cancel->load()) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return cancel == nullptr || !cancel->load();
}

} // namespace pi::provider
