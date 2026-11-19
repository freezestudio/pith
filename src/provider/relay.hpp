#pragma once

// 可热切换的 provider 包装：AgentLoop 持有它，运行时替换内部实现。

#include "provider/types.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace pi::provider {

class RelayProvider final : public Provider {
public:
  explicit RelayProvider(std::shared_ptr<Provider> inner);

  void set(std::shared_ptr<Provider> inner);
  // 设置 fallback 链；按顺序尝试，失败且未产生增量时切换。
  void set_chain(std::vector<std::shared_ptr<Provider>> chain);
  // 切换到下一个 provider 时回调（下标, 失败原因），用于提示用户。
  using FallbackCallback = std::function<void(std::size_t, const std::string&)>;
  void set_fallback_callback(FallbackCallback callback);
  // 失败 provider 的冷却时间；冷却期内后续请求直接跳到下一个 provider。
  // 0 表示不做健康跳过；默认 30s。
  void set_cooldown_ms(std::int64_t ms);
  [[nodiscard]] std::int64_t cooldown_ms() const noexcept;

  [[nodiscard]] Api api() const noexcept override;
  [[nodiscard]] std::uint64_t generation() const noexcept override;
  ChatResult chat(const ChatRequest& request, const EventCallback& on_event = {},
                  const std::atomic_bool* cancel = nullptr) override;

private:
  mutable std::mutex mutex_;
  std::shared_ptr<Provider> inner_;
  std::vector<std::shared_ptr<Provider>> chain_;
  FallbackCallback fallback_callback_;
  std::vector<std::chrono::steady_clock::time_point> unhealthy_until_;
  std::int64_t cooldown_ms_ = 30000;
  mutable std::atomic<std::uint64_t> generation_{0};
  Api api_ = Api::OpenAiCompletions;
};

} // namespace pi::provider
