#include "platform/net.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace pi::platform {

#if defined(_WIN32)

namespace {

bool ensure_winsock() {
  static const bool ready = [] {
    WSADATA data{};
    return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  return ready;
}

class WinSocket final : public Socket {
public:
  explicit WinSocket(SOCKET handle) : handle_(handle) {}
  ~WinSocket() override { close(); }

  std::optional<std::size_t> read_some(char* buffer, std::size_t size, int timeout_ms) override {
    if (handle_ == INVALID_SOCKET) {
      return std::size_t{0};
    }
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(handle_, &readable);
    timeval timeout{};
    timeout.tv_sec = timeout_ms / 1000;
    timeout.tv_usec = (timeout_ms % 1000) * 1000;
    const int ready = ::select(0, &readable, nullptr, nullptr,
                               timeout_ms < 0 ? nullptr : &timeout);
    if (ready == 0) {
      return std::nullopt;
    }
    if (ready == SOCKET_ERROR) {
      return std::size_t{0};
    }
    const int got = ::recv(handle_, buffer, static_cast<int>(size), 0);
    if (got > 0) {
      return static_cast<std::size_t>(got);
    }
    if (got == 0) {
      return std::size_t{0};
    }
    const int error = ::WSAGetLastError();
    if (error == WSAEWOULDBLOCK || error == WSAETIMEDOUT) {
      return std::nullopt;
    }
    return std::size_t{0};
  }

  bool write_all(std::string_view bytes) override {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
      const int n = ::send(handle_, bytes.data() + sent,
                           static_cast<int>(std::min<std::size_t>(bytes.size() - sent, 1 << 20)), 0);
      if (n <= 0) {
        return false;
      }
      sent += static_cast<std::size_t>(n);
    }
    return true;
  }

  void close() override {
    if (handle_ != INVALID_SOCKET) {
      ::closesocket(handle_);
      handle_ = INVALID_SOCKET;
    }
  }

private:
  SOCKET handle_ = INVALID_SOCKET;
};

} // namespace

LoopbackListener::~LoopbackListener() { close(); }

Result<std::unique_ptr<LoopbackListener>> LoopbackListener::bind(int port) {
  if (!ensure_winsock()) {
    return fail("Winsock 初始化失败");
  }
  const SOCKET handle = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (handle == INVALID_SOCKET) {
    return fail("无法创建 OAuth 回调 socket");
  }
  BOOL one = TRUE;
  ::setsockopt(handle, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one),
               sizeof(one));

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(static_cast<std::uint16_t>(port));
  if (::bind(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      ::listen(handle, 4) != 0) {
    ::closesocket(handle);
    return fail("无法绑定 OAuth 回调端口 " + std::to_string(port));
  }
  int length = sizeof(address);
  if (::getsockname(handle, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
    ::closesocket(handle);
    return fail("无法读取 OAuth 回调端口");
  }
  auto listener = std::unique_ptr<LoopbackListener>(new LoopbackListener());
  listener->handle_ = static_cast<std::uintptr_t>(handle);
  listener->port_ = ntohs(address.sin_port);
  return listener;
}

int LoopbackListener::wait_readable(int timeout_ms) {
  if (handle_ == static_cast<std::uintptr_t>(-1)) {
    return -1;
  }
  fd_set readable;
  FD_ZERO(&readable);
  const SOCKET handle = static_cast<SOCKET>(handle_);
  FD_SET(handle, &readable);
  timeval timeout{};
  timeout.tv_sec = timeout_ms / 1000;
  timeout.tv_usec = (timeout_ms % 1000) * 1000;
  const int ready = ::select(0, &readable, nullptr, nullptr,
                             timeout_ms < 0 ? nullptr : &timeout);
  if (ready == SOCKET_ERROR) {
    return -1;
  }
  return ready > 0 ? 1 : 0;
}

Result<std::unique_ptr<Socket>> LoopbackListener::accept() {
  if (handle_ == static_cast<std::uintptr_t>(-1)) {
    return fail("OAuth 回调服务器未启动");
  }
  const SOCKET client = ::accept(static_cast<SOCKET>(handle_), nullptr, nullptr);
  if (client == INVALID_SOCKET) {
    return fail("accept 失败");
  }
  // 浏览器或探测连接可能只发一半请求；避免单连接永久阻塞。
  DWORD timeout_ms = 5000;
  ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms),
               sizeof(timeout_ms));
  return std::unique_ptr<Socket>{new WinSocket{client}};
}

Result<std::unique_ptr<Socket>> connect_loopback(int port) {
  if (!ensure_winsock()) {
    return fail("Winsock 初始化失败");
  }
  const SOCKET handle = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (handle == INVALID_SOCKET) {
    return fail("无法创建 socket");
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(static_cast<std::uint16_t>(port));
  if (::connect(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    ::closesocket(handle);
    return fail("连接 127.0.0.1:" + std::to_string(port) + " 失败");
  }
  DWORD timeout_ms = 5000;
  ::setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms),
               sizeof(timeout_ms));
  return std::unique_ptr<Socket>{new WinSocket{handle}};
}

void LoopbackListener::close() {
  if (handle_ != static_cast<std::uintptr_t>(-1)) {
    ::closesocket(static_cast<SOCKET>(handle_));
    handle_ = static_cast<std::uintptr_t>(-1);
  }
}

#else

namespace {

class PosixSocket final : public Socket {
public:
  explicit PosixSocket(int handle) : handle_(handle) {}
  ~PosixSocket() override { close(); }

  std::optional<std::size_t> read_some(char* buffer, std::size_t size, int timeout_ms) override {
    if (handle_ < 0) {
      return std::size_t{0};
    }
    pollfd pfd{handle_, POLLIN, 0};
    const int ready = ::poll(&pfd, 1, timeout_ms);
    if (ready == 0) {
      return std::nullopt;
    }
    if (ready < 0) {
      if (errno == EINTR) {
        return std::nullopt;
      }
      return std::size_t{0};
    }
    const ssize_t n = ::recv(handle_, buffer, size, 0);
    if (n > 0) {
      return static_cast<std::size_t>(n);
    }
    if (n == 0) {
      return std::size_t{0};
    }
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
      return std::nullopt;
    }
    return std::size_t{0};
  }

  bool write_all(std::string_view bytes) override {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
#if defined(MSG_NOSIGNAL)
      const ssize_t n = ::send(handle_, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
#else
      const ssize_t n = ::send(handle_, bytes.data() + sent, bytes.size() - sent, 0);
#endif
      if (n <= 0) {
        if (n < 0 && errno == EINTR) {
          continue;
        }
        return false;
      }
      sent += static_cast<std::size_t>(n);
    }
    return true;
  }

  void close() override {
    if (handle_ >= 0) {
      ::close(handle_);
      handle_ = -1;
    }
  }

private:
  int handle_ = -1;
};

} // namespace

LoopbackListener::~LoopbackListener() { close(); }

Result<std::unique_ptr<LoopbackListener>> LoopbackListener::bind(int port) {
  const int handle = ::socket(AF_INET, SOCK_STREAM, 0);
  if (handle < 0) {
    return fail("无法创建 OAuth 回调 socket");
  }
  int one = 1;
  ::setsockopt(handle, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(static_cast<std::uint16_t>(port));
  if (::bind(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      ::listen(handle, 4) != 0) {
    ::close(handle);
    return fail("无法绑定 OAuth 回调端口 " + std::to_string(port));
  }
  socklen_t length = sizeof(address);
  if (::getsockname(handle, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
    ::close(handle);
    return fail("无法读取 OAuth 回调端口");
  }
  auto listener = std::unique_ptr<LoopbackListener>(new LoopbackListener());
  listener->handle_ = static_cast<std::uintptr_t>(handle);
  listener->port_ = ntohs(address.sin_port);
  return listener;
}

int LoopbackListener::wait_readable(int timeout_ms) {
  if (handle_ == static_cast<std::uintptr_t>(-1)) {
    return -1;
  }
  pollfd pfd{static_cast<int>(handle_), POLLIN, 0};
  const int ready = ::poll(&pfd, 1, timeout_ms);
  if (ready < 0) {
    return errno == EINTR ? 0 : -1;
  }
  return ready > 0 ? 1 : 0;
}

Result<std::unique_ptr<Socket>> LoopbackListener::accept() {
  if (handle_ == static_cast<std::uintptr_t>(-1)) {
    return fail("OAuth 回调服务器未启动");
  }
  const int client = ::accept(static_cast<int>(handle_), nullptr, nullptr);
  if (client < 0) {
    return fail("accept 失败");
  }
  timeval timeout{5, 0};
  ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  return std::unique_ptr<Socket>{new PosixSocket{client}};
}

Result<std::unique_ptr<Socket>> connect_loopback(int port) {
  const int handle = ::socket(AF_INET, SOCK_STREAM, 0);
  if (handle < 0) {
    return fail("无法创建 socket");
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(static_cast<std::uint16_t>(port));
  if (::connect(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    ::close(handle);
    return fail("连接 127.0.0.1:" + std::to_string(port) + " 失败");
  }
  timeval timeout{5, 0};
  ::setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  return std::unique_ptr<Socket>{new PosixSocket{handle}};
}

void LoopbackListener::close() {
  if (handle_ != static_cast<std::uintptr_t>(-1)) {
    ::close(static_cast<int>(handle_));
    handle_ = static_cast<std::uintptr_t>(-1);
  }
}

#endif

} // namespace pi::platform
