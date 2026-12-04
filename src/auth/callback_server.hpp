#pragma once

// OAuth 浏览器登录的本地回调服务器（127.0.0.1，单次回调）。
//
// 只用于 CLI：监听 loopback，解析 GET <path>?code=...&state=...，
// 返回一个极简 HTML 页面后关闭连接。支持 port=0 自动分配。

#include "base/error.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace pi::platform {
class LoopbackListener;
}

namespace pi::auth {

struct OAuthCallback {
  std::string code;
  std::string state;
  // 授权服务器返回的 error（如 access_denied）；非空时 code 为空。
  std::string error;
  std::string error_description;
};

// 百分号解码（application/x-www-form-urlencoded 的 query 值）。
[[nodiscard]] std::string url_decode(std::string_view text);

class OAuthCallbackServer {
public:
  ~OAuthCallbackServer();
  OAuthCallbackServer(const OAuthCallbackServer&) = delete;
  OAuthCallbackServer& operator=(const OAuthCallbackServer&) = delete;

  // 绑定 127.0.0.1:port（0 = 系统分配），path 形如 /callback。
  [[nodiscard]] static Result<std::unique_ptr<OAuthCallbackServer>> start(std::string path,
                                                                          int port = 0);

  [[nodiscard]] int port() const noexcept { return port_; }

  // host 默认 localhost：授权服务器通常只接受 localhost 回调。
  [[nodiscard]] std::string redirect_uri(std::string_view host = "localhost") const;

  // 阻塞等待一次有效回调；超时返回错误。状态校验由调用方完成。
  [[nodiscard]] Result<OAuthCallback> wait(std::int64_t timeout_ms);

  void close();

private:
  OAuthCallbackServer() = default;

  std::unique_ptr<platform::LoopbackListener> listener_;
  int port_ = 0;
  std::string path_;
};

} // namespace pi::auth
