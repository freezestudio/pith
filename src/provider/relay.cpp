#include "provider/relay.hpp"

#include <stdexcept>
#include <utility>

namespace pi::provider {

RelayProvider::RelayProvider(std::shared_ptr<Provider> inner) {
  if (!inner) {
    throw std::invalid_argument("RelayProvider 需要非空 provider");
  }
  api_ = inner->api();
  inner_ = std::move(inner);
}

void RelayProvider::set(std::shared_ptr<Provider> inner) {
  if (!inner) {
    throw std::invalid_argument("RelayProvider::set 收到空 provider");
  }
  std::lock_guard lock(mutex_);
  api_ = inner->api();
  inner_ = std::move(inner);
}

Api RelayProvider::api() const noexcept {
  return api_;
}

ChatResult RelayProvider::chat(const ChatRequest& request, const EventCallback& on_event,
                               const std::atomic_bool* cancel) {
  std::shared_ptr<Provider> inner;
  {
    std::lock_guard lock(mutex_);
    inner = inner_;
  }
  return inner->chat(request, on_event, cancel);
}

} // namespace pi::provider
