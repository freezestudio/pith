#pragma once

// OAuth 设备码登录与 token 刷新。
//
// 目前实现 GitHub Copilot（RFC 8628 设备码 → GitHub access token →
// Copilot token）；另支持 auth.json 中带 tokenUrl/clientId 的通用
// refresh_token 流程。浏览器授权码 + PKCE 未实现。

#include "provider/types.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace pi::auth {

struct DeviceCode {
  std::string device_code;
  std::string user_code;
  std::string verification_uri;
  int interval_seconds = 5;
  std::int64_t expires_in_seconds = 900;
};

struct OAuthEndpoints {
  std::string device_code_url;
  std::string access_token_url;
  std::string copilot_token_url;
  std::string user_agent = "GitHubCopilotChat/0.35.0";
};

// enterprise 为空表示 github.com；否则用于 github.example.com 的 GHE。
[[nodiscard]] OAuthEndpoints github_copilot_endpoints(const std::string& enterprise);

// 设备码登录。on_device 在拿到 user_code 后调用一次（用于提示用户）。
// wait_before_first_poll 为 false 时立即轮询（测试用）。
[[nodiscard]] std::optional<provider::Json>
login_github_copilot(const OAuthEndpoints& endpoints, std::int64_t timeout_ms,
                     const std::function<void(const DeviceCode&)>& on_device,
                     bool wait_before_first_poll, std::string& error);

// 用 GitHub access token 换取 Copilot token，写入 type=oauth 条目。
[[nodiscard]] std::optional<provider::Json> refresh_github_copilot(const OAuthEndpoints& endpoints,
                                                                   const std::string& github_token,
                                                                   const std::string& enterprise,
                                                                   std::string& error);

// 刷新 auth.json 中的 oauth 条目；返回更新后的条目。
[[nodiscard]] std::optional<provider::Json>
refresh_oauth_entry(const std::string& provider, const provider::Json& entry, std::string& error);

// 读取 expires（毫秒）；0 表示未知/不过期。
[[nodiscard]] std::int64_t credential_expires_ms(const provider::Json& entry);

// 距离过期不足 skew_ms 时返回 true。
[[nodiscard]] bool credential_expired(const provider::Json& entry, std::int64_t skew_ms = 60'000);

// 从 Copilot token 的 proxy-ep 推导 API base URL。
[[nodiscard]] std::string copilot_base_url(const std::string& token, const std::string& enterprise);

} // namespace pi::auth
