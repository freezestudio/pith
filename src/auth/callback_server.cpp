#include "auth/callback_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <unordered_map>

namespace pi::auth {

namespace {

constexpr const char* kSuccessPage =
    "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
    "<title>Authentication successful</title></head><body>"
    "<h1>Authentication successful</h1>"
    "<p>You may close this page and return to the terminal.</p></body></html>";

constexpr const char* kErrorPage =
    "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
    "<title>Authentication failed</title></head><body>"
    "<h1>Authentication failed</h1>"
    "<p>Return to the terminal for details.</p></body></html>";

void respond(int client, int status, std::string_view reason, std::string_view page) {
  std::string response = "HTTP/1.1 " + std::to_string(status) + " " + std::string{reason} + "\r\n";
  response += "Content-Type: text/html; charset=utf-8\r\n";
  response += "Cache-Control: no-store\r\n";
  response += "Content-Length: " + std::to_string(page.size()) + "\r\n";
  response += "Connection: close\r\n\r\n";
  response += page;
  std::size_t sent = 0;
  while (sent < response.size()) {
    const ssize_t n = ::write(client, response.data() + sent, response.size() - sent);
    if (n <= 0) {
      break;
    }
    sent += static_cast<std::size_t>(n);
  }
}

[[nodiscard]] std::string read_request(int client) {
  std::string data;
  char buffer[2048];
  while (data.size() < 64 * 1024) {
    const ssize_t n = ::read(client, buffer, sizeof(buffer));
    if (n <= 0) {
      break;
    }
    data.append(buffer, static_cast<std::size_t>(n));
    if (data.find("\r\n\r\n") != std::string::npos || data.find("\n\n") != std::string::npos) {
      break;
    }
  }
  return data;
}

// 解析 "GET /callback?code=x&state=y HTTP/1.1"。
[[nodiscard]] std::string request_target(const std::string& request) {
  const std::size_t begin = request.find(' ');
  if (begin == std::string::npos) {
    return {};
  }
  const std::size_t end = request.find(' ', begin + 1);
  if (end == std::string::npos) {
    return {};
  }
  return request.substr(begin + 1, end - begin - 1);
}

[[nodiscard]] std::unordered_map<std::string, std::string> parse_query(std::string_view target) {
  std::unordered_map<std::string, std::string> params;
  const std::size_t mark = target.find('?');
  if (mark == std::string_view::npos) {
    return params;
  }
  std::string_view query = target.substr(mark + 1);
  while (!query.empty()) {
    const std::size_t amp = query.find('&');
    const std::string_view pair = query.substr(0, amp);
    if (!pair.empty()) {
      const std::size_t eq = pair.find('=');
      const std::string key = url_decode(pair.substr(0, eq));
      const std::string value =
          eq == std::string_view::npos ? std::string{} : url_decode(pair.substr(eq + 1));
      params[key] = value;
    }
    if (amp == std::string_view::npos) {
      break;
    }
    query.remove_prefix(amp + 1);
  }
  return params;
}

} // namespace

std::string url_decode(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '+') {
      out.push_back(' ');
      continue;
    }
    if (text[i] == '%' && i + 2 < text.size()) {
      const auto hex_value = [](char c) -> int {
        if (c >= '0' && c <= '9') {
          return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
          return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
          return c - 'A' + 10;
        }
        return -1;
      };
      const int high = hex_value(text[i + 1]);
      const int low = hex_value(text[i + 2]);
      if (high >= 0 && low >= 0) {
        out.push_back(static_cast<char>((high << 4) | low));
        i += 2;
        continue;
      }
    }
    out.push_back(text[i]);
  }
  return out;
}

OAuthCallbackServer::~OAuthCallbackServer() { close(); }

Result<std::unique_ptr<OAuthCallbackServer>> OAuthCallbackServer::start(std::string path,
                                                                        int port) {
  auto server = std::unique_ptr<OAuthCallbackServer>(new OAuthCallbackServer());
  if (path.empty()) {
    path = "/callback";
  }
  if (!path.starts_with('/')) {
    path.insert(path.begin(), '/');
  }
  server->path_ = std::move(path);

  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return fail("无法创建 OAuth 回调 socket");
  }
  int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(static_cast<std::uint16_t>(port));
  if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      ::listen(fd, 4) != 0) {
    ::close(fd);
    return fail("无法绑定 OAuth 回调端口 " + std::to_string(port));
  }
  socklen_t length = sizeof(address);
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
    ::close(fd);
    return fail("无法读取 OAuth 回调端口");
  }
  server->fd_ = fd;
  server->port_ = ntohs(address.sin_port);
  return server;
}

std::string OAuthCallbackServer::redirect_uri(std::string_view host) const {
  const std::string host_text{host};
  const std::string authority =
      host_text.find(':') != std::string::npos ? "[" + host_text + "]" : host_text;
  return "http://" + authority + ":" + std::to_string(port_) + path_;
}

Result<OAuthCallback> OAuthCallbackServer::wait(std::int64_t timeout_ms) {
  if (fd_ < 0) {
    return fail("OAuth 回调服务器未启动");
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (true) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      return fail("OAuth 回调超时");
    }
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    pollfd descriptor{fd_, POLLIN, 0};
    const int ready = ::poll(&descriptor, 1, static_cast<int>(remaining));
    if (ready < 0) {
      if (errno == EINTR) {
        continue;
      }
      return fail("OAuth 回调 poll 失败");
    }
    if (ready == 0) {
      return fail("OAuth 回调超时");
    }
    if ((descriptor.revents & POLLIN) == 0) {
      return fail("OAuth 回调监听失败");
    }
    const int client = ::accept(fd_, nullptr, nullptr);
    if (client < 0) {
      continue;
    }
    // 浏览器或探测连接可能只发一半请求；避免单连接卡死整个流程。
    timeval timeout{5, 0};
    ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    const std::string request = read_request(client);
    const std::string target = request_target(request);
    const std::size_t mark = target.find('?');
    const std::string path = target.substr(0, mark);
    if (!request.starts_with("GET ") || path != path_) {
      respond(client, 404, "Not Found", kErrorPage);
      ::close(client);
      continue;
    }
    const auto params = parse_query(target);

    OAuthCallback callback;
    if (const auto it = params.find("error"); it != params.end()) {
      callback.error = it->second;
      if (const auto message = params.find("error_description"); message != params.end()) {
        callback.error_description = message->second;
      }
      respond(client, 400, "Bad Request", kErrorPage);
      ::close(client);
      return callback;
    }
    if (const auto it = params.find("code"); it != params.end()) {
      callback.code = it->second;
    }
    if (const auto it = params.find("state"); it != params.end()) {
      callback.state = it->second;
    }
    if (callback.code.empty()) {
      respond(client, 400, "Bad Request", kErrorPage);
      ::close(client);
      continue;
    }
    respond(client, 200, "OK", kSuccessPage);
    ::close(client);
    return callback;
  }
}

void OAuthCallbackServer::close() {
  if (fd_ >= 0) {
    ::shutdown(fd_, SHUT_RDWR);
    ::close(fd_);
    fd_ = -1;
  }
}

} // namespace pi::auth
