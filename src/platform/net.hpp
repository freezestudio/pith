#pragma once

// 本地回环 TCP 监听（OAuth 回调、测试）：POSIX socket / Winsock。
//
// 只监听 127.0.0.1，生命周期内通常只接受一个连接。

#include "base/error.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace pi::platform {

class Socket {
public:
  virtual ~Socket() = default;
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;

  // 返回 nullopt = 超时/暂无数据，0 = EOF。
  [[nodiscard]] virtual std::optional<std::size_t> read_some(char* buffer, std::size_t size,
                                                             int timeout_ms) = 0;
  virtual bool write_all(std::string_view bytes) = 0;
  virtual void close() = 0;

protected:
  Socket() = default;
};

class LoopbackListener {
public:
  ~LoopbackListener();
  LoopbackListener(const LoopbackListener&) = delete;
  LoopbackListener& operator=(const LoopbackListener&) = delete;

  // port=0 表示系统分配。绑定/监听失败返回 Error。
  [[nodiscard]] static Result<std::unique_ptr<LoopbackListener>> bind(int port = 0);

  [[nodiscard]] int port() const noexcept { return port_; }

  // 1 = 可读，0 = 超时，-1 = 错误。
  [[nodiscard]] int wait_readable(int timeout_ms);

  // 接受一个连接；失败返回 Error。
  [[nodiscard]] Result<std::unique_ptr<Socket>> accept();

  void close();

private:
  LoopbackListener() = default;

  std::uintptr_t handle_ = static_cast<std::uintptr_t>(-1);
  int port_ = 0;
};

// 连接 127.0.0.1:port（测试与 OAuth 本地客户端用）。
[[nodiscard]] Result<std::unique_ptr<Socket>> connect_loopback(int port);

} // namespace pi::platform
