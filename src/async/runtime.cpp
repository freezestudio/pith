#include "async/runtime.hpp"

#include <algorithm>

namespace pi::async {

std::uint32_t Runtime::default_threads() noexcept {
  const auto hw = std::thread::hardware_concurrency();
  // agent 场景并发度低，线程过多反而浪费内存
  return std::clamp<std::uint32_t>(hw == 0 ? 4 : hw, 2, 8);
}

Runtime::Runtime(std::uint32_t threads) : pool_(threads == 0 ? default_threads() : threads) {}

Runtime::~Runtime() = default;

} // namespace pi::async
