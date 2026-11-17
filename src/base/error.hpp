#pragma once

// 通用错误与 Result<T>。
//
// 新接口优先返回 Result<T>，替代 `bool + std::string& error`。
// 与异常并存：构造/IO 等不可预期失败仍可抛异常，业务失败用 Result。

#include <expected>
#include <string>
#include <utility>

namespace pi {

struct Error {
  std::string message;

  Error() = default;
  explicit Error(std::string text) : message(std::move(text)) {}
};

template <class T> using Result = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error> fail(std::string message) {
  return std::unexpected<Error>(Error{std::move(message)});
}

} // namespace pi
