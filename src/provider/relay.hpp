#pragma once

// 可热切换的 provider 包装：AgentLoop 持有它，运行时替换内部实现。

#include "provider/types.hpp"

#include <memory>
#include <mutex>

namespace pi::provider {

class RelayProvider final : public Provider {
public:
  explicit RelayProvider(std::shared_ptr<Provider> inner);

  void set(std::shared_ptr<Provider> inner);

  [[nodiscard]] Api api() const noexcept override;
  ChatResult chat(const ChatRequest& request, const EventCallback& on_event = {},
                  const std::atomic_bool* cancel = nullptr) override;

private:
  mutable std::mutex mutex_;
  std::shared_ptr<Provider> inner_;
  Api api_ = Api::OpenAiCompletions;
};

} // namespace pi::provider
