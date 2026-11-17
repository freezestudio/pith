#include "provider/relay.hpp"

#include <exception>
#include <stdexcept>
#include <utility>

namespace pi::provider {

RelayProvider::RelayProvider(std::shared_ptr<Provider> inner) {
  if (!inner) {
    throw std::invalid_argument("RelayProvider 需要非空 provider");
  }
  api_ = inner->api();
  inner_ = std::move(inner);
  chain_.clear();
  chain_.push_back(inner_);
}

void RelayProvider::set(std::shared_ptr<Provider> inner) {
  if (!inner) {
    throw std::invalid_argument("RelayProvider::set 收到空 provider");
  }
  std::lock_guard lock(mutex_);
  api_ = inner->api();
  inner_ = std::move(inner);
  chain_.clear();
  chain_.push_back(inner_);
}

void RelayProvider::set_fallback_callback(FallbackCallback callback) {
  std::lock_guard lock(mutex_);
  fallback_callback_ = std::move(callback);
}

void RelayProvider::set_chain(std::vector<std::shared_ptr<Provider>> chain) {
  if (chain.empty() || !chain.front()) {
    throw std::invalid_argument("RelayProvider::set_chain 需要非空 provider");
  }
  std::lock_guard lock(mutex_);
  api_ = chain.front()->api();
  inner_ = chain.front();
  chain_ = std::move(chain);
}

Api RelayProvider::api() const noexcept {
  return api_;
}

ChatResult RelayProvider::chat(const ChatRequest& request, const EventCallback& on_event,
                               const std::atomic_bool* cancel) {
  std::vector<std::shared_ptr<Provider>> chain;
  FallbackCallback fallback_callback;
  {
    std::lock_guard lock(mutex_);
    chain = chain_;
    fallback_callback = fallback_callback_;
    if (chain.empty()) {
      chain.push_back(inner_);
    }
  }
  std::exception_ptr last_error;
  for (std::size_t i = 0; i < chain.size(); ++i) {
    bool streamed = false;
    const EventCallback wrapped = [&](const StreamEvent& event) {
      streamed = true;
      if (on_event) {
        on_event(event);
      }
    };
    try {
      return chain[i]->chat(request, wrapped, cancel);
    } catch (...) {
      last_error = std::current_exception();
      if (streamed || (cancel != nullptr && cancel->load(std::memory_order_relaxed))) {
        std::rethrow_exception(last_error);
      }
      if (fallback_callback && i + 1 < chain.size()) {
        std::string reason = "未知错误";
        try {
          std::rethrow_exception(last_error);
        } catch (const std::exception& e) {
          reason = e.what();
        } catch (...) {
        }
        fallback_callback(i + 1, reason);
      }
    }
  }
  if (last_error) {
    std::rethrow_exception(last_error);
  }
  throw std::runtime_error("provider chain 为空");
}

} // namespace pi::provider
