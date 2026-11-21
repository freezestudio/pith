#pragma once

// OAuth 设备码登录与 token 刷新。
//
// 目前实现 GitHub Copilot（RFC 8628 设备码 → GitHub access token →
// Copilot token）；另支持 auth.json 中带 tokenUrl/clientId 的通用
// refresh_token 流程。浏览器授权码 + PKCE 未实现。

#include "base/error.hpp"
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

// ---------------------------------------------------------------------------
// Anthropic（Claude Pro/Max）浏览器授权码 + PKCE
// ---------------------------------------------------------------------------

struct AnthropicOAuth {
  std::string authorize_url = "https://claude.ai/oauth/authorize";
  std::string token_url = "https://platform.claude.com/v1/oauth/token";
  std::string client_id = "9d1c250a-e61b-44d9-88ed-5944d1962f5e";
  std::string scopes =
      "org:create_api_key user:profile user:inference user:sessions:claude_code "
      "user:mcp_servers user:file_upload";
  // 首选回调端口；被占用时 login_anthropic_browser 会回退到系统分配端口。
  int callback_port = 53692;
};

// 一次登录的 PKCE 上下文（授权 URL 与后续换 token 都需要）。
struct AnthropicLoginStart {
  std::string verifier;
  std::string state;
  std::string challenge;
  std::string redirect_uri;
  std::string url;
  // anthropic_parse_redirect 的结果。
  std::string code;
};

// 生成 PKCE + 授权 URL；redirect_uri 由调用方提供（回调服务器或复制码模式）。
[[nodiscard]] AnthropicLoginStart anthropic_login_start(const AnthropicOAuth& config,
                                                        std::string_view redirect_uri);

// 解析粘贴的授权结果：完整回调 URL、`code#state`、`code=...&state=...` 或裸 code。
[[nodiscard]] AnthropicLoginStart anthropic_parse_redirect(const AnthropicLoginStart& start,
                                                           std::string_view input);

// 用授权码换 token；成功后返回可直接写入 auth.json 的 oauth 条目。
[[nodiscard]] Result<provider::Json>
anthropic_exchange_code(const AnthropicOAuth& config, const AnthropicLoginStart& start,
                        std::string_view code, std::string_view state);

// 启动本地回调服务器并等待浏览器跳转；绑定失败自动改用随机端口。
// on_url 在拿到授权 URL 后调用一次（用于打印/打开浏览器）。
[[nodiscard]] Result<provider::Json>
login_anthropic_browser(const AnthropicOAuth& config,
                        const std::function<void(std::string_view url,
                                                 std::string_view redirect_uri)>& on_url,
                        std::int64_t timeout_ms = 300'000);

// 刷新 anthropic oauth 条目（JSON refresh_token）。
[[nodiscard]] Result<provider::Json> refresh_anthropic_token(const AnthropicOAuth& config,
                                                             const std::string& refresh_token,
                                                             const provider::Json& entry);

// enterprise 为空表示 github.com；否则用于 github.example.com 的 GHE。
[[nodiscard]] OAuthEndpoints github_copilot_endpoints(const std::string& enterprise);

// 设备码登录。on_device 在拿到 user_code 后调用一次（用于提示用户）。
// wait_before_first_poll 为 false 时立即轮询（测试用）。
[[nodiscard]] Result<provider::Json>
login_github_copilot(const OAuthEndpoints& endpoints, std::int64_t timeout_ms,
                     const std::function<void(const DeviceCode&)>& on_device,
                     bool wait_before_first_poll);

// 用 GitHub access token 换取 Copilot token，写入 type=oauth 条目。
[[nodiscard]] Result<provider::Json> refresh_github_copilot(const OAuthEndpoints& endpoints,
                                                            const std::string& github_token,
                                                            const std::string& enterprise);

// 刷新 auth.json 中的 oauth 条目；返回更新后的条目。
[[nodiscard]] Result<provider::Json> refresh_oauth_entry(const std::string& provider,
                                                         const provider::Json& entry);

// 读取 expires（毫秒）；0 表示未知/不过期。
[[nodiscard]] std::int64_t credential_expires_ms(const provider::Json& entry);

// 距离过期不足 skew_ms 时返回 true。
[[nodiscard]] bool credential_expired(const provider::Json& entry, std::int64_t skew_ms = 60'000);

// 从 Copilot token 的 proxy-ep 推导 API base URL。
[[nodiscard]] std::string copilot_base_url(const std::string& token, const std::string& enterprise);

} // namespace pi::auth
