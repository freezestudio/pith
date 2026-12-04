#pragma once

#include <ctime>
#include <mutex>

namespace pi::base {

// 把 time_t 转成 UTC/本地 tm 的可移植封装。
//
// std::gmtime / std::localtime 返回共享的静态缓冲区，且 MSVC 没有
// gmtime_r/localtime_r。业务代码统一走这两个 helper，避免平台条件编译。
namespace detail {

inline std::tm time_copy(std::time_t value, std::tm* (*convert)(const std::time_t*)) {
  static std::mutex mutex;
  std::tm out{};
  const std::lock_guard<std::mutex> lock(mutex);
#ifdef _MSC_VER
#pragma warning(suppress : 4996)
#endif
  if (const std::tm* result = convert(&value)) {
    out = *result;
  }
  return out;
}

} // namespace detail

[[nodiscard]] inline std::tm gmtime_copy(std::time_t value) {
  return detail::time_copy(value, &std::gmtime);
}

[[nodiscard]] inline std::tm localtime_copy(std::time_t value) {
  return detail::time_copy(value, &std::localtime);
}

} // namespace pi::base
