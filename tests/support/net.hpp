#pragma once

// 测试用的小型 HTTP/TCP 工具：只依赖 platform::LoopbackListener/Socket，
// 让 socket server 测试在 Linux/macOS/Windows 上共用同一份代码。

#include "platform/net.hpp"

#include <cctype>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

namespace pi::test {

class TcpServer {
public:
  TcpServer() {
    auto bound = pi::platform::LoopbackListener::bind(0);
    if (bound) {
      listener_ = std::move(*bound);
    }
  }

  [[nodiscard]] int port() const { return listener_ ? listener_->port() : 0; }
  [[nodiscard]] bool ok() const { return listener_ != nullptr; }

  [[nodiscard]] std::unique_ptr<pi::platform::Socket> accept() {
    if (!listener_) {
      return nullptr;
    }
    auto socket = listener_->accept();
    return socket ? std::move(*socket) : nullptr;
  }

  void close() {
    if (listener_) {
      listener_->close();
    }
  }

private:
  std::unique_ptr<pi::platform::LoopbackListener> listener_;
};

inline std::string read_http_request(pi::platform::Socket& socket, std::size_t max_bytes = 4U << 20) {
  std::string data;
  char buffer[4096];
  std::size_t header_end = std::string::npos;
  while (data.size() < max_bytes) {
    header_end = data.find("\r\n\r\n");
    if (header_end != std::string::npos) {
      break;
    }
    const auto n = socket.read_some(buffer, sizeof(buffer), 5000);
    if (!n.has_value() || *n == 0) {
      return data;
    }
    data.append(buffer, *n);
  }
  if (header_end == std::string::npos) {
    return data;
  }
  const std::size_t body_start = header_end + 4;
  std::size_t content_length = 0;
  std::string lower = data.substr(0, header_end);
  for (char& c : lower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  if (const std::size_t key = lower.find("content-length:"); key != std::string::npos) {
    content_length =
        static_cast<std::size_t>(std::strtoul(data.c_str() + key + 15, nullptr, 10));
  }
  while (data.size() < body_start + content_length && data.size() < max_bytes) {
    const auto n = socket.read_some(buffer, sizeof(buffer), 5000);
    if (!n.has_value() || *n == 0) {
      break;
    }
    data.append(buffer, *n);
  }
  return data;
}

inline bool write_http_response(pi::platform::Socket& socket, int status, std::string_view body,
                                std::string_view content_type = "text/plain",
                                std::string_view headers = {}) {
  std::string response = "HTTP/1.1 " + std::to_string(status) + " X\r\n";
  if (!content_type.empty()) {
    response += "Content-Type: " + std::string{content_type} + "\r\n";
  }
  response += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  response += "Connection: close\r\n";
  response += headers;
  response += "\r\n";
  response += body;
  return socket.write_all(response);
}

inline std::string read_all(pi::platform::Socket& socket, int timeout_ms = 5000) {
  std::string data;
  char buffer[4096];
  while (true) {
    const auto n = socket.read_some(buffer, sizeof(buffer), timeout_ms);
    if (!n.has_value() || *n == 0) {
      break;
    }
    data.append(buffer, *n);
  }
  return data;
}

inline std::string http_get(int port, std::string_view path, int read_timeout_ms = 5000) {
  auto socket = pi::platform::connect_loopback(port);
  if (!socket) {
    return {};
  }
  const std::string request =
      "GET " + std::string{path} + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
  if (!(*socket)->write_all(request)) {
    return {};
  }
  return read_all(**socket, read_timeout_ms);
}

} // namespace pi::test
