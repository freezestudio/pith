#include "context/cache_warmer.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>

namespace pi::context {

namespace {

constexpr double kMillion = 1'000'000.0;

} // namespace

CacheWarmingDecision evaluate_cache_warming(std::int64_t prompt_tokens,
                                            const provider::CostRates& rates,
                                            const CacheWarmingSettings& settings) {
  CacheWarmingDecision decision;
  if (prompt_tokens <= 0) {
    decision.reason = "没有可复用的 prompt 前缀";
    return decision;
  }

  const double cache_read_cost = static_cast<double>(prompt_tokens) * rates.cache_read / kMillion;
  const double output_cost = rates.output / kMillion;
  decision.warm_cost = cache_read_cost + output_cost;

  const double miss_rate = rates.cache_write > 0.0 ? rates.cache_write : rates.input;
  const double miss_delta = std::max(0.0, miss_rate - rates.cache_read);
  decision.miss_cost = static_cast<double>(prompt_tokens) * miss_delta / kMillion;
  decision.economics_available = decision.warm_cost > 0.0 || decision.miss_cost > 0.0;
  if (!decision.economics_available) {
    decision.reason = "缺少模型价格";
    return decision;
  }

  decision.expected_savings =
      settings.idle_continuation_probability * decision.miss_cost - decision.warm_cost;
  decision.warm = decision.expected_savings >= settings.min_expected_savings;
  if (!decision.warm) {
    decision.reason = "预期节省不足";
  }
  return decision;
}

std::optional<std::int64_t> cache_warming_delay_ms(std::int64_t ttl_ms, std::int64_t min_ttl_ms) {
  if (ttl_ms <= 0 || ttl_ms <= min_ttl_ms) {
    return std::nullopt;
  }
  // 90% TTL，同时给下一次真实请求留出最多 10 秒余量（短 TTL 用 ttl-1）。
  const std::int64_t margin = std::min<std::int64_t>(10'000, ttl_ms - 1);
  const std::int64_t delay = std::min(ttl_ms * 9 / 10, ttl_ms - margin);
  return std::max<std::int64_t>(1, delay);
}

CacheWarmer::CacheWarmer(provider::Provider& provider) : provider_(provider) {}

CacheWarmer::~CacheWarmer() {
  cancel();
}

void CacheWarmer::arm(const provider::ChatRequest& request, std::int64_t prompt_tokens,
                      std::int64_t ttl_ms, const provider::CostRates& rates,
                      const CacheWarmingSettings& settings) {
  cancel();

  const CacheWarmingDecision decision = evaluate_cache_warming(prompt_tokens, rates, settings);
  if (!settings.enabled || !decision.warm) {
    return;
  }
  const auto delay = cache_warming_delay_ms(ttl_ms, settings.min_ttl_ms);
  if (!delay) {
    return;
  }

  {
    std::lock_guard lock(mutex_);
    request_ = request;
    generation_ = provider_.generation();
    last_outcome_ = CacheWarmingOutcome{};
    stop_ = false;
    scheduled_ = true;
    abort_warm_.store(false, std::memory_order_relaxed);
  }
  thread_ = std::thread([this, delay_ms = *delay] { worker(delay_ms); });
}

void CacheWarmer::cancel() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
    cv_.notify_all();
  }
  abort_warm_.store(true, std::memory_order_relaxed);
  if (thread_.joinable()) {
    thread_.join();
  }
  {
    std::lock_guard lock(mutex_);
    scheduled_ = false;
    in_flight_ = false;
    request_.reset();
    stop_ = false;
  }
}

bool CacheWarmer::active() const {
  std::lock_guard lock(mutex_);
  return scheduled_ || in_flight_;
}

CacheWarmingOutcome CacheWarmer::last_outcome() const {
  std::lock_guard lock(mutex_);
  return last_outcome_;
}

void CacheWarmer::set_on_warmed(WarmedCallback callback) {
  std::lock_guard lock(mutex_);
  on_warmed_ = std::move(callback);
}

void CacheWarmer::worker(std::int64_t delay_ms) {
  std::unique_lock lock(mutex_);
  if (cv_.wait_for(lock, std::chrono::milliseconds(delay_ms), [this] { return stop_; })) {
    return;
  }
  if (stop_ || !request_) {
    return;
  }
  const provider::ChatRequest request = *request_;
  const std::uint64_t generation = generation_;
  scheduled_ = false;
  in_flight_ = true;
  abort_warm_.store(false, std::memory_order_relaxed);
  lock.unlock();

  CacheWarmingOutcome outcome;
  if (provider_.generation() != generation) {
    outcome.attempted = true;
    outcome.aborted = true;
    outcome.error = "provider 已切换，跳过缓存预热";
  } else {
    outcome = replay(request, &abort_warm_);
  }

  WarmedCallback callback;
  {
    lock.lock();
    in_flight_ = false;
    last_outcome_ = outcome;
    callback = on_warmed_;
    lock.unlock();
  }
  if (callback) {
    callback(outcome);
  }
}

CacheWarmingOutcome CacheWarmer::replay(const provider::ChatRequest& request,
                                        const std::atomic_bool* abort) {
  CacheWarmingOutcome outcome;
  outcome.attempted = true;

  provider::ChatRequest replay = request;
  replay.max_tokens = 1;
  try {
    provider::ChatResult result = provider_.chat(replay, {}, abort);
    outcome.usage = result.usage;
    if (abort != nullptr && abort->load(std::memory_order_relaxed)) {
      outcome.aborted = true;
      return outcome;
    }
    outcome.warmed = result.stop_reason != "error";
    if (!outcome.warmed) {
      outcome.error = result.stop_reason.empty() ? "预热请求失败" : result.stop_reason;
    }
  } catch (const std::exception& e) {
    if (abort != nullptr && abort->load(std::memory_order_relaxed)) {
      outcome.aborted = true;
    } else {
      outcome.error = e.what();
    }
  }
  return outcome;
}

} // namespace pi::context
