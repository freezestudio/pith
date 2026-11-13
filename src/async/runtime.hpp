#pragma once

// stdexec 薄封装层。
//
// 设计原则（见 docs/04-标准与TUI决策.md）：
//   1. sender 类型不跨头文件扩散：业务层只拿到 sender 或普通函数；
//   2. 阻塞 I/O 一律丢线程池，不把 libcurl multi 包装成 sender；
//   3. 流式回调在 then 内部同步循环，不为每个 chunk 建 sender；
//   4. TUI 渲染循环不使用本层。

#include <exec/start_detached.hpp>
#include <exec/static_thread_pool.hpp>
#include <stdexec/execution.hpp>

#include <cstdint>
#include <functional>
#include <future>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace pi::async {

namespace ex = stdexec;

class Runtime {
public:
  explicit Runtime(std::uint32_t threads = default_threads());
  ~Runtime();

  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;
  Runtime(Runtime&&) = delete;
  Runtime& operator=(Runtime&&) = delete;

  [[nodiscard]] exec::static_thread_pool& pool() noexcept { return pool_; }
  [[nodiscard]] auto scheduler() noexcept { return pool_.get_scheduler(); }

  // 在池上执行一个阻塞任务，返回惰性 sender。
  // 用法：ex::sync_wait(rt.on_pool([&] { return blocking_call(); }));
  template <class F> [[nodiscard]] auto on_pool(F&& fn) {
    return ex::starts_on(scheduler(), ex::just() | ex::then(std::forward<F>(fn)));
  }

  // 即发即忘（长生命周期任务请配合 async_scope / stop_source）。
  template <class F> void detach(F&& fn) { exec::start_detached(on_pool(std::forward<F>(fn))); }

  // 动态数量的并行 map，结果保持输入顺序。
  // 固定数量的并行组合优先用 stdexec::when_all（编译期可检查）。
  template <class T, class F>
  [[nodiscard]] auto parallel_map(const std::vector<T>& items, F fn) const
      -> std::vector<std::invoke_result_t<F, const T&>> {
    using R = std::invoke_result_t<F, const T&>;
    std::vector<std::future<R>> futures;
    futures.reserve(items.size());
    for (const auto& item : items) {
      const T* slot = &item; // items 在调用期间保持存活
      futures.push_back(std::async(std::launch::async, [fn, slot] { return fn(*slot); }));
    }
    std::vector<R> out;
    out.reserve(items.size());
    for (auto& f : futures) {
      out.push_back(f.get());
    }
    return out;
  }

private:
  static std::uint32_t default_threads() noexcept;

  exec::static_thread_pool pool_;
};

} // namespace pi::async
