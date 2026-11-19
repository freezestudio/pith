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
  unhealthy_until_.assign(1, {});
  generation_.fetch_add(1, std::memory_order_relaxed);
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
  unhealthy_until_.assign(1, {});
  generation_.fetch_add(1, std::memory_order_relaxed);
}

void RelayProvider::set_fallback_callback(FallbackCallback callback) {
  std::lock_guard lock(mutex_);
  fallback_callback_ = std::move(callback);
}

void RelayProvider::set_cooldown_ms(std::int64_t ms) {
  std::lock_guard lock(mutex_);
  cooldown_ms_ = ms < 0 ? 0 : ms;
  if (cooldown_ms_ == 0) {
    unhealthy_until_.assign(unhealthy_until_.size(), {});
  }
}

std::int64_t RelayProvider::cooldown_ms() const noexcept {
  std::lock_guard lock(mutex_);
  return cooldown_ms_;
}

void RelayProvider::set_chain(std::vector<std::shared_ptr<Provider>> chain) {
  if (chain.empty() || !chain.front()) {
    throw std::invalid_argument("RelayProvider::set_chain 需要非空 provider");
  }
  std::lock_guard lock(mutex_);
  api_ = chain.front()->api();
  inner_ = chain.front();
  chain_ = std::move(chain);
  unhealthy_until_.assign(chain_.size(), {});
  generation_.fetch_add(1, std::memory_order_relaxed);
}

Api RelayProvider::api() const noexcept {
  return api_;
}

std::uint64_t RelayProvider::generation() const noexcept {
  return generation_.load(std::memory_order_relaxed);
}

ChatResult RelayProvider::chat(const ChatRequest& request, const EventCallback& on_event,
                               const std::atomic_bool* cancel) {
  std::vector<std::shared_ptr<Provider>> chain;
  std::vector<std::chrono::steady_clock::time_point> unhealthy;
  FallbackCallback fallback_callback;
  std::int64_t cooldown_ms = 0;
  {
    std::lock_guard lock(mutex_);
    chain = chain_;
    fallback_callback = fallback_callback_;
    cooldown_ms = cooldown_ms_;
    if (chain.empty()) {
      chain.push_back(inner_);
    }
    unhealthy = unhealthy_until_;
    if (unhealthy.size() != chain.size()) {
      unhealthy.assign(chain.size(), {});
    }
  }
  // 提交健康状态；链已变化时丢弃，避免覆盖新链。
  auto commit_health = [&] {
    std::lock_guard lock(mutex_);
    if (unhealthy_until_.size() == unhealthy.size()) {
      unhealthy_until_ = unhealthy;
    }
  };

  const auto now = std::chrono::steady_clock::now();
  std::size_t start = chain.size();
  std::size_t earliest = 0;
  for (std::size_t i = 0; i < chain.size(); ++i) {
    if (unhealthy[i] <= now) {
      start = i;
      break;
    }
    if (unhealthy[i] < unhealthy[earliest]) {
      earliest = i;
    }
  }
  // 全部处于冷却：探测最早恢复的一个，避免直接失败。
  if (start == chain.size()) {
    start = earliest;
  }

  std::exception_ptr last_error;
  for (std::size_t i = start; i < chain.size(); ++i) {
    if (i != start && unhealthy[i] > now) {
      continue;
    }
    bool streamed = false;
    const EventCallback wrapped = [&](const StreamEvent& event) {
      streamed = true;
      if (on_event) {
        on_event(event);
      }
    };
    try {
      ChatResult result = chain[i]->chat(request, wrapped, cancel);
      unhealthy[i] = {};
      commit_health();
      return result;
    } catch (...) {
      last_error = std::current_exception();
      bool aborted = cancel != nullptr && cancel->load(std::memory_order_relaxed);
      if (!aborted) {
        try {
          std::rethrow_exception(last_error);
        } catch (const ProviderError& error) {
          aborted = error.kind == ErrorKind::Aborted;
        } catch (...) {
        }
      }
      if (streamed || aborted) {
        commit_health();
        std::rethrow_exception(last_error);
      }
      if (cooldown_ms > 0) {
        unhealthy[i] = now + std::chrono::milliseconds(cooldown_ms);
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
  commit_health();
  if (last_error) {
    std::rethrow_exception(last_error);
  }
  throw std::runtime_error("provider chain 为空");
}

} // namespace pi::provider
