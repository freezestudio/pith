#pragma once

// 空闲 prompt cache 预热。
//
// 真实请求写入 prompt cache 后，在 TTL 到期前以相同前缀重放一次
// max_tokens=1 的请求，让缓存条目继续存活。是否值得预热按 pi 的
// evaluateCacheWarming 经济模型判断：命中缓存的成本、失效后的成本差、
// 空闲时下一次真实请求到达的概率。
//
// 只在 agent 空闲（一轮 run 结束）后调度；真实请求开始前必须 cancel()，
// 避免与 provider 并发请求。

#include "provider/types.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace pi::context {

struct CacheWarmingSettings {
  bool enabled = true;
  // streaming：只在工具执行期间预热；false 为 idle（run 结束后预热）。
  bool streaming = false;
  // 期望节省低于该金额时不预热（USD）。
  double min_expected_savings = 0.05;
  // 空闲时下一次真实请求在 TTL 内到达的概率。
  double idle_continuation_probability = 0.15;
  // 过短的 TTL 不值得调度；测试可设为 0。
  std::int64_t min_ttl_ms = 10'000;
};

struct CacheWarmingDecision {
  bool warm = false;
  std::string reason;
  double warm_cost = 0.0;
  double miss_cost = 0.0;
  double expected_savings = 0.0;
  bool economics_available = false;
};

// 与 pi 一致：missCost = cacheWrite 单价（无则 input 单价）与 cacheRead 单价之差；
// warmCost = cacheRead 单价 + 1 个 output token。
[[nodiscard]] CacheWarmingDecision evaluate_cache_warming(std::int64_t prompt_tokens,
                                                          const provider::CostRates& rates,
                                                          const CacheWarmingSettings& settings);

// TTL 的 90%，最多保留 10 秒余量；过短时返回 nullopt。
[[nodiscard]] std::optional<std::int64_t> cache_warming_delay_ms(std::int64_t ttl_ms,
                                                                 std::int64_t min_ttl_ms = 10'000);

struct CacheWarmingOutcome {
  bool attempted = false;
  bool warmed = false;
  bool aborted = false;
  std::string error;
  provider::Usage usage;
};

class CacheWarmer {
public:
  using WarmedCallback = std::function<void(const CacheWarmingOutcome&)>;

  explicit CacheWarmer(provider::Provider& provider);
  ~CacheWarmer();

  CacheWarmer(const CacheWarmer&) = delete;
  CacheWarmer& operator=(const CacheWarmer&) = delete;

  // 以 request 为模板调度一次预热；ttl_ms<=0 或经济性不足时不启动。
  void arm(const provider::ChatRequest& request, std::int64_t prompt_tokens, std::int64_t ttl_ms,
           const provider::CostRates& rates, const CacheWarmingSettings& settings = {});

  // 取消计时/进行中的请求并等待线程退出。
  void cancel();

  [[nodiscard]] bool active() const;

  // 最近一次预热的结果（没有执行过时 attempted=false）。
  [[nodiscard]] CacheWarmingOutcome last_outcome() const;

  // 预热结束后回调（成功、失败、取消都会触发；在 warmer 线程执行）。
  void set_on_warmed(WarmedCallback callback);

private:
  void worker(std::int64_t delay_ms);
  CacheWarmingOutcome replay(const provider::ChatRequest& request, const std::atomic_bool* abort);

  provider::Provider& provider_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::thread thread_;
  bool stop_ = false;
  bool scheduled_ = false;
  bool in_flight_ = false;
  std::optional<provider::ChatRequest> request_;
  std::uint64_t generation_ = 0;
  CacheWarmingOutcome last_outcome_;
  WarmedCallback on_warmed_;
  std::atomic_bool abort_warm_{false};
};

} // namespace pi::context
