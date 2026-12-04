#include "agent/loop.hpp"
#include "tool_api/tool.hpp"
#include "context/cache_warmer.hpp"
#include "provider/types.hpp"
#include "session/store.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

using pi::agent::AgentLoop;
using pi::agent::AgentOptions;
using pi::agent::ToolRegistry;
using pi::context::CacheWarmingSettings;
using pi::provider::ChatRequest;
using pi::provider::ChatResult;
using pi::provider::CostRates;
using pi::provider::Json;

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-cache-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

class ThreadSafeProvider final : public pi::provider::Provider {
public:
  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }

  ChatResult chat(const ChatRequest& request, const pi::provider::EventCallback&,
                  const std::atomic_bool*) override {
    {
      std::lock_guard lock(mutex_);
      requests_.push_back(request);
    }
    cv_.notify_all();
    ChatResult result;
    result.text = "ok";
    result.stop_reason = "stop";
    result.provider = "mock";
    result.model = "mock-model";
    result.usage.input_tokens = 1'000'000;
    result.usage.output_tokens = 2;
    result.usage.total_tokens = 1'000'002;
    return result;
  }

  bool wait_for_calls(std::size_t count, std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return cv_.wait_for(lock, timeout, [&] { return requests_.size() >= count; });
  }

  std::size_t call_count() const {
    std::lock_guard lock(mutex_);
    return requests_.size();
  }

  ChatRequest request_at(std::size_t index) const {
    std::lock_guard lock(mutex_);
    return requests_.at(index);
  }

private:
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<ChatRequest> requests_;
};

class GenerationProvider final : public pi::provider::Provider {
public:
  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }
  [[nodiscard]] std::uint64_t generation() const noexcept override {
    return gen.load(std::memory_order_relaxed);
  }
  ChatResult chat(const ChatRequest&, const pi::provider::EventCallback&,
                  const std::atomic_bool*) override {
    ++calls;
    ChatResult result;
    result.text = "ok";
    result.stop_reason = "stop";
    return result;
  }
  std::atomic<std::uint64_t> gen{0};
  std::atomic_int calls{0};
};

class FallbackIdentityProvider final : public pi::provider::Provider {
public:
  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }
  ChatResult chat(const ChatRequest&, const pi::provider::EventCallback&,
                  const std::atomic_bool*) override {
    ++calls;
    ChatResult result;
    result.text = "ok";
    result.stop_reason = "stop";
    result.provider = "fallback";
    result.model = "fallback-model";
    result.usage.input_tokens = 1'000'000;
    result.usage.output_tokens = 2;
    result.usage.total_tokens = 1'000'002;
    return result;
  }
  std::atomic_int calls{0};
};

bool near(double a, double b) {
  return std::abs(a - b) < 1e-9;
}

void test_decision() {
  CacheWarmingSettings settings;
  settings.min_ttl_ms = 0;
  settings.min_expected_savings = 0.0;
  const CostRates rates{1.0, 2.0, 0.01, 1.0};

  const auto good = pi::context::evaluate_cache_warming(1'000'000, rates, settings);
  check(good.warm && good.economics_available, "decision: 有收益时预热");
  check(near(good.warm_cost, 0.010002), "decision: warm cost");
  check(near(good.miss_cost, 0.99), "decision: miss cost");
  check(good.expected_savings > 0.0, "decision: 期望节省为正");

  settings.min_expected_savings = 1.0;
  check(!pi::context::evaluate_cache_warming(1'000'000, rates, settings).warm,
        "decision: 阈值不足不预热");

  const auto free = pi::context::evaluate_cache_warming(1'000'000, CostRates{}, settings);
  check(!free.economics_available && !free.warm, "decision: 无价格不预热");
  check(!pi::context::evaluate_cache_warming(0, rates, settings).warm,
        "decision: 无 prompt 不预热");

  check(pi::context::cache_warming_delay_ms(300'000, 10'000).value_or(0) == 270'000,
        "delay: 90% TTL");
  check(pi::context::cache_warming_delay_ms(5'000, 0).value_or(0) == 1, "delay: 短 TTL 立即调度");
  check(!pi::context::cache_warming_delay_ms(5'000, 10'000).has_value(),
        "delay: 低于最小 TTL 不调度");
}

ChatRequest sample_request() {
  ChatRequest request;
  request.system = "系统提示";
  request.messages.push_back(Json{
      {"role", "user"}, {"content", Json::array({Json{{"type", "text"}, {"text", "hello"}}})}});
  request.max_tokens = 4096;
  request.cache_retention = pi::provider::CacheRetention::Short;
  return request;
}

void test_warm_once() {
  ThreadSafeProvider provider;
  pi::context::CacheWarmer warmer(provider);
  CacheWarmingSettings settings;
  settings.min_ttl_ms = 0;
  settings.min_expected_savings = 0.01;

  const CostRates rates{1.0, 2.0, 0.01, 1.0};
  warmer.arm(sample_request(), 1'000'000, 200, rates, settings);
  check(warmer.active(), "warm: 已调度");
  check(provider.wait_for_calls(1, std::chrono::milliseconds(2000)), "warm: 请求已发出");

  const ChatRequest replay = provider.request_at(0);
  check(replay.max_tokens == 1, "warm: max_tokens=1");
  check(replay.system == "系统提示" && replay.messages.size() == 1, "warm: 前缀保持一致");
  check(replay.cache_retention == pi::provider::CacheRetention::Short,
        "warm: 保留 cache retention");

  // 等 worker 写回结果。
  for (int i = 0; i < 40 && warmer.active(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  const auto outcome = warmer.last_outcome();
  check(outcome.attempted && outcome.warmed, "warm: 记录成功");
  check(outcome.usage.input_tokens == 1'000'000, "warm: 记录 usage");
  check(!warmer.active(), "warm: 完成后不活跃");
}

void test_cancel() {
  ThreadSafeProvider provider;
  pi::context::CacheWarmer warmer(provider);
  CacheWarmingSettings settings;
  settings.min_ttl_ms = 0;
  settings.min_expected_savings = 0.0;
  warmer.arm(sample_request(), 1'000'000, 500, CostRates{1.0, 2.0, 0.01, 1.0}, settings);
  check(warmer.active(), "cancel: 已调度");
  warmer.cancel();
  check(!warmer.active(), "cancel: 立即取消");
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  check(provider.call_count() == 0, "cancel: 不再发出请求");
}

void test_skipped() {
  ThreadSafeProvider provider;
  pi::context::CacheWarmer warmer(provider);

  CacheWarmingSettings disabled;
  disabled.enabled = false;
  warmer.arm(sample_request(), 1'000'000, 200, CostRates{1.0, 2.0, 0.01, 1.0}, disabled);
  check(!warmer.active(), "skip: 关闭不调度");

  CacheWarmingSettings unpriced;
  unpriced.min_ttl_ms = 0;
  warmer.arm(sample_request(), 1'000'000, 200, CostRates{}, unpriced);
  check(!warmer.active(), "skip: 无价格不调度");

  CacheWarmingSettings settings;
  settings.min_ttl_ms = 0;
  warmer.arm(sample_request(), 1'000'000, 0, CostRates{1.0, 2.0, 0.01, 1.0}, settings);
  check(!warmer.active(), "skip: 无 TTL 不调度");

  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  check(provider.call_count() == 0, "skip: 没有请求");
}

void test_generation_guard() {
  GenerationProvider provider;
  pi::context::CacheWarmer warmer(provider);
  CacheWarmingSettings settings;
  settings.min_ttl_ms = 0;
  settings.min_expected_savings = 0.0;
  warmer.arm(sample_request(), 1'000'000, 200, CostRates{1.0, 2.0, 0.01, 1.0}, settings);
  check(warmer.active(), "generation: 已调度");
  provider.gen.store(7, std::memory_order_relaxed);
  for (int i = 0; i < 40; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!warmer.active()) {
      break;
    }
  }
  check(provider.calls.load() == 0, "generation: 切换后不发送预热");
  const auto outcome = warmer.last_outcome();
  check(outcome.attempted && outcome.aborted &&
            outcome.error.find("provider 已切换") != std::string::npos,
        "generation: 记录跳过原因");
}

void test_fallback_identity_skip() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "fallback.jsonl", "/tmp");
  ToolRegistry tools;
  FallbackIdentityProvider provider;

  AgentOptions options;
  options.system = "系统提示";
  options.provider = "primary";
  options.model = "primary-model";
  options.cache_retention = pi::provider::CacheRetention::Short;
  options.cache_ttl_ms = 200;
  options.cost_rates = CostRates{1.0, 2.0, 0.01, 1.0};
  options.cache_warming.min_ttl_ms = 0;
  options.cache_warming.min_expected_savings = 0.01;

  AgentLoop loop(provider, session, tools, options);
  const auto result = loop.run("hello", {});
  check(result.completed, "fallback warm: run 完成");
  check(!loop.cache_warming_active(), "fallback warm: 不调度预热");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  check(provider.calls.load() == 1, "fallback warm: 没有额外请求");
}

void test_agent_idle_warm() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "warm.jsonl", "/tmp");
  ToolRegistry tools;
  ThreadSafeProvider provider;

  AgentOptions options;
  options.system = "系统提示";
  options.cache_retention = pi::provider::CacheRetention::Short;
  options.cache_ttl_ms = 200;
  options.cost_rates = CostRates{1.0, 2.0, 0.01, 1.0};
  options.cache_warming.min_ttl_ms = 0;
  options.cache_warming.min_expected_savings = 0.01;

  AgentLoop loop(provider, session, tools, options);
  std::atomic_bool observed{false};
  loop.set_cache_warming_observer([&observed](const pi::context::CacheWarmingOutcome& outcome) {
    if (outcome.warmed) {
      observed.store(true, std::memory_order_relaxed);
    }
  });
  const auto result = loop.run("hello", {});
  check(result.completed, "agent warm: run 完成");
  check(provider.wait_for_calls(2, std::chrono::milliseconds(2000)),
        "agent warm: 空闲后发出预热请求");
  for (int i = 0; i < 40 && !observed.load(std::memory_order_relaxed); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  check(observed.load(std::memory_order_relaxed), "agent warm: 观察者收到成功预热");
  if (provider.call_count() >= 2) {
    const ChatRequest first = provider.request_at(0);
    const ChatRequest replay = provider.request_at(1);
    check(replay.max_tokens == 1, "agent warm: 预热 max_tokens=1");
    check(first.system == replay.system, "agent warm: system 一致");
    check(first.messages.size() == replay.messages.size(), "agent warm: 消息前缀一致");
  }

  for (int i = 0; i < 40 && session.size() < 3; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  check(session.size() == 3, "agent warm: 写入 usage entry");
  const auto branch = session.active_branch();
  if (branch.size() == 3) {
    check(branch[2]->is("usage"), "agent warm: entry type usage");
    check(branch[2]->raw().value("kind", "") == "cache_warm", "agent warm: kind cache_warm");
    check(branch[2]->raw()["usage"]["cost"].value("total", 0.0) >= 0.0,
          "agent warm: usage 含 cost");
  }
  loop.cancel_cache_warming();
}

} // namespace

int main() {
  test_decision();
  test_warm_once();
  test_cancel();
  test_skipped();
  test_generation_guard();
  test_fallback_identity_skip();
  test_agent_idle_warm();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("cache_warmer: all checks passed");
  return 0;
}
