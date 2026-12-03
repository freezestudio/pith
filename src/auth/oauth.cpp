#include "auth/oauth.hpp"

#include "auth/callback_server.hpp"
#include "auth/pkce.hpp"
#include "provider/http.hpp"

#include <cctype>
#include <chrono>
#include <string_view>
#include <thread>

namespace pi::auth {

namespace {

using Json = provider::Json;

constexpr const char* kCopilotClientId = "Iv1.b507a08c87ecfe98";
constexpr const char* kCopilotApiVersion = "2026-06-01";
constexpr const char* kUserAgent = "GitHubCopilotChat/0.35.0";

std::string form_encode(std::string_view text) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(text.size() * 3);
  for (unsigned char c : text) {
    if (std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

std::vector<std::string> copilot_headers(const std::string& user_agent) {
  return {"Accept: application/json",
          "User-Agent: " + user_agent,
          "Editor-Version: vscode/1.107.0",
          "Editor-Plugin-Version: copilot-chat/0.35.0",
          "Copilot-Integration-Id: vscode-chat",
          "X-GitHub-Api-Version: " + std::string{kCopilotApiVersion}};
}

bool parse_json_body(const std::string& body, Json& out, std::string& error) {
  try {
    out = Json::parse(body);
  } catch (const std::exception& e) {
    error = std::string{"OAuth 响应不是合法 JSON: "} + e.what();
    return false;
  }
  if (!out.is_object()) {
    error = "OAuth 响应不是 JSON 对象";
    return false;
  }
  return true;
}

bool post_form(const std::string& url, const std::vector<std::string>& extra_headers,
               const std::string& form, Json& out, std::string& error) {
  std::vector<std::string> headers = copilot_headers(kUserAgent);
  headers.push_back("Content-Type: application/x-www-form-urlencoded");
  headers.insert(headers.end(), extra_headers.begin(), extra_headers.end());

  std::string body;
  const auto response = provider::post_json_stream(
      url, headers, form, [&](std::string_view bytes) { body.append(bytes); }, 30'000);
  if (!response.ok()) {
    error = provider::describe_http_error(response);
    return false;
  }
  return parse_json_body(body, out, error);
}

bool get_json(const std::string& url, const std::vector<std::string>& headers, Json& out,
              std::string& error) {
  std::string body;
  const auto response =
      provider::get_json(url, headers, [&](std::string_view bytes) { body.append(bytes); }, 30'000);
  if (!response.ok()) {
    error = provider::describe_http_error(response);
    return false;
  }
  return parse_json_body(body, out, error);
}

bool copilot_exchange(const OAuthEndpoints& endpoints, const std::string& github_token,
                      const std::string& enterprise, Json& out, std::string& error) {
  auto headers = copilot_headers(endpoints.user_agent);
  headers.push_back("Authorization: Bearer " + github_token);
  Json response;
  if (!get_json(endpoints.copilot_token_url, headers, response, error)) {
    return false;
  }
  if (!response.contains("token") || !response["token"].is_string()) {
    error = "Copilot token 响应缺少 token";
    return false;
  }
  const std::string token = response["token"].get<std::string>();
  const auto expires_at = response.value("expires_at", std::int64_t{0});
  out = Json::object();
  out["type"] = "oauth";
  out["access"] = token;
  out["refresh"] = github_token;
  out["expires"] = expires_at > 0 ? expires_at * 1000 - 5 * 60 * 1000 : 0;
  const std::string base_url = copilot_base_url(token, enterprise);
  if (!base_url.empty()) {
    out["baseUrl"] = base_url;
  }
  if (!enterprise.empty()) {
    out["enterpriseUrl"] = enterprise;
  }
  return true;
}

bool post_json_request(const std::string& url, const Json& body, Json& out, std::string& error) {
  const std::vector<std::string> headers{
      "Accept: application/json",
      "Content-Type: application/json",
      "User-Agent: pith/" + std::string{"0.0.0"},
  };
  std::string response_body;
  const auto response = provider::post_json_stream(
      url, headers, body.dump(), [&](std::string_view bytes) { response_body.append(bytes); },
      30'000);
  if (!response.ok()) {
    error = provider::describe_http_error(response);
    return false;
  }
  return parse_json_body(response_body, out, error);
}

Json oauth_entry_from_token(const Json& token, std::string_view token_url,
                            std::string_view client_id, std::string_view oauth_name) {
  Json entry = Json::object();
  entry["type"] = "oauth";
  entry["access"] = token.value("access_token", std::string{});
  if (token.contains("refresh_token") && token["refresh_token"].is_string()) {
    entry["refresh"] = token["refresh_token"];
  }
  if (token.contains("expires_in") && token["expires_in"].is_number()) {
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    entry["expires"] =
        now + static_cast<std::int64_t>(token["expires_in"].get<double>() * 1000) - 5 * 60 * 1000;
  }
  if (!token_url.empty()) {
    entry["tokenUrl"] = std::string{token_url};
  }
  if (!client_id.empty()) {
    entry["clientId"] = std::string{client_id};
  }
  if (!oauth_name.empty()) {
    entry["oauth"] = std::string{oauth_name};
  }
  return entry;
}

} // namespace

OAuthEndpoints github_copilot_endpoints(const std::string& enterprise) {
  const std::string domain = enterprise.empty() ? "github.com" : enterprise;
  OAuthEndpoints endpoints;
  endpoints.device_code_url = "https://" + domain + "/login/device/code";
  endpoints.access_token_url = "https://" + domain + "/login/oauth/access_token";
  endpoints.copilot_token_url = "https://api." + domain + "/copilot_internal/v2/token";
  endpoints.user_agent = kUserAgent;
  return endpoints;
}

Result<Json> login_github_copilot(const OAuthEndpoints& endpoints, std::int64_t timeout_ms,
                                  const std::function<void(const DeviceCode&)>& on_device,
                                  bool wait_before_first_poll) {
  std::string error;
  const std::string form =
      "client_id=" + form_encode(kCopilotClientId) + "&scope=" + form_encode("read:user");
  Json device_json;
  if (!post_form(endpoints.device_code_url, {}, form, device_json, error)) {
    return fail(std::move(error));
  }

  DeviceCode device;
  if (!device_json.contains("device_code") || !device_json["device_code"].is_string() ||
      !device_json.contains("user_code") || !device_json["user_code"].is_string() ||
      !device_json.contains("verification_uri") || !device_json["verification_uri"].is_string()) {
    return fail("设备码响应缺少必要字段");
  }
  device.device_code = device_json["device_code"].get<std::string>();
  device.user_code = device_json["user_code"].get<std::string>();
  device.verification_uri = device_json["verification_uri"].get<std::string>();
  device.interval_seconds = device_json.value("interval", 5);
  device.expires_in_seconds = device_json.value("expires_in", std::int64_t{900});
  if (device.interval_seconds < 0) {
    device.interval_seconds = 5;
  }
  if (on_device) {
    on_device(device);
  }

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  std::int64_t interval_ms = static_cast<std::int64_t>(device.interval_seconds) * 1000;
  bool first = true;

  while (std::chrono::steady_clock::now() < deadline) {
    if (first && wait_before_first_poll) {
      first = false;
      if (interval_ms > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
      }
    } else if (interval_ms > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
    }
    first = false;

    const std::string token_form =
        "client_id=" + form_encode(kCopilotClientId) +
        "&device_code=" + form_encode(device.device_code) +
        "&grant_type=" + form_encode("urn:ietf:params:oauth:grant-type:device_code");
    Json token_json;
    if (!post_form(endpoints.access_token_url, {}, token_form, token_json, error)) {
      return fail(std::move(error));
    }
    if (token_json.contains("access_token") && token_json["access_token"].is_string()) {
      Json credential;
      if (!copilot_exchange(endpoints, token_json["access_token"].get<std::string>(), "",
                            credential, error)) {
        return fail(std::move(error));
      }
      return credential;
    }

    const std::string code = token_json.value("error", "");
    if (code == "authorization_pending") {
      continue;
    }
    if (code == "slow_down") {
      interval_ms += 5000;
      continue;
    }
    if (code == "expired_token") {
      return fail("设备码已过期，请重新登录");
    }
    if (code == "access_denied") {
      return fail("用户拒绝了授权");
    }
    std::string message = "设备码登录失败: " + (code.empty() ? token_json.dump() : code);
    const std::string description = token_json.value("error_description", std::string{});
    if (!description.empty()) {
      message += ": " + description;
    }
    return fail(std::move(message));
  }

  return fail("设备码登录超时");
}

Result<Json> refresh_github_copilot(const OAuthEndpoints& endpoints,
                                    const std::string& github_token,
                                    const std::string& enterprise) {
  Json credential;
  std::string error;
  if (!copilot_exchange(endpoints, github_token, enterprise, credential, error)) {
    return fail(std::move(error));
  }
  return credential;
}

std::int64_t credential_expires_ms(const Json& entry) {
  if (!entry.is_object()) {
    return 0;
  }
  const auto it = entry.find("expires");
  if (it == entry.end() || !it->is_number()) {
    return 0;
  }
  std::int64_t expiry = it->get<std::int64_t>();
  if (expiry > 0 && expiry < 10'000'000'000LL) {
    expiry *= 1000;
  }
  return expiry;
}

bool credential_expired(const Json& entry, std::int64_t skew_ms) {
  const std::int64_t expiry = credential_expires_ms(entry);
  if (expiry <= 0) {
    return false;
  }
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
  return expiry <= now + skew_ms;
}

AnthropicLoginStart anthropic_login_start(const AnthropicOAuth& config,
                                          std::string_view redirect_uri) {
  const PkcePair pair = generate_pkce_pair();
  AnthropicLoginStart start;
  start.verifier = pair.verifier;
  start.challenge = pair.challenge;
  // 与 pi 一致：用 verifier 充当 state（授权服务器会原样回传）。
  start.state = pair.verifier;
  start.redirect_uri = std::string{redirect_uri};
  start.url = config.authorize_url + "?code=true&client_id=" + form_encode(config.client_id) +
              "&response_type=code&redirect_uri=" + form_encode(start.redirect_uri) +
              "&scope=" + form_encode(config.scopes) +
              "&code_challenge=" + form_encode(start.challenge) +
              "&code_challenge_method=S256&state=" + form_encode(start.state);
  return start;
}

namespace {

std::string query_param(std::string_view url, std::string_view name) {
  const std::size_t mark = url.find('?');
  if (mark == std::string_view::npos) {
    return {};
  }
  std::string_view query = url.substr(mark + 1);
  while (!query.empty()) {
    const std::size_t amp = query.find('&');
    const std::string_view pair = query.substr(0, amp);
    const std::size_t eq = pair.find('=');
    if (eq != std::string_view::npos && pair.substr(0, eq) == name) {
      return url_decode(pair.substr(eq + 1));
    }
    if (amp == std::string_view::npos) {
      break;
    }
    query.remove_prefix(amp + 1);
  }
  return {};
}

} // namespace

AnthropicLoginStart anthropic_parse_redirect(const AnthropicLoginStart& start,
                                             std::string_view input) {
  AnthropicLoginStart out = start;
  std::string value;
  for (char c : input) {
    if (!std::isspace(static_cast<unsigned char>(c))) {
      value.push_back(c);
    }
  }
  if (value.empty()) {
    return out;
  }
  if (value.find("://") != std::string::npos) {
    out.code = query_param(value, "code");
    if (const std::string state = query_param(value, "state"); !state.empty()) {
      out.state = state;
    }
    return out;
  }
  if (const std::size_t hash = value.find('#'); hash != std::string::npos) {
    out.code = value.substr(0, hash);
    out.state = value.substr(hash + 1);
    return out;
  }
  if (value.find("code=") != std::string::npos) {
    const std::string code = query_param("?" + value, "code");
    const std::string state = query_param("?" + value, "state");
    out.code = code;
    if (!state.empty()) {
      out.state = state;
    }
    return out;
  }
  out.code = value;
  return out;
}

Result<Json> anthropic_exchange_code(const AnthropicOAuth& config, const AnthropicLoginStart& start,
                                     std::string_view code, std::string_view state) {
  if (code.empty()) {
    return fail("缺少授权码");
  }
  // state 必须回传且完全匹配：允许空 state 会让任意网页/本地进程
  // 伪造 callback，把受害者账号绑到攻击者控制的授权码上（login CSRF）。
  if (state != start.state) {
    return fail("OAuth state 不匹配");
  }
  const Json body{{"grant_type", "authorization_code"},
                  {"client_id", config.client_id},
                  {"code", std::string{code}},
                  {"state", std::string{state}},
                  {"redirect_uri", start.redirect_uri},
                  {"code_verifier", start.verifier}};
  Json token;
  std::string error;
  if (!post_json_request(config.token_url, body, token, error)) {
    return fail(std::move(error));
  }
  if (!token.contains("access_token") || !token["access_token"].is_string()) {
    return fail("token 响应缺少 access_token");
  }
  return oauth_entry_from_token(token, config.token_url, config.client_id, "anthropic");
}

Result<Json>
login_anthropic_browser(const AnthropicOAuth& config,
                        const std::function<void(std::string_view url,
                                                 std::string_view redirect_uri)>& on_url,
                        std::int64_t timeout_ms) {
  auto server = OAuthCallbackServer::start("/callback", config.callback_port);
  if (!server) {
    // 首选端口被占用时退回系统分配端口（Anthropic 接受任意 loopback 端口）。
    server = OAuthCallbackServer::start("/callback", 0);
  }
  if (!server) {
    return fail("无法启动 OAuth 回调服务器: " + server.error().message);
  }
  const AnthropicLoginStart start = anthropic_login_start(config, (*server)->redirect_uri());
  if (on_url) {
    on_url(start.url, start.redirect_uri);
  }
  auto callback = (*server)->wait(timeout_ms);
  if (!callback) {
    return fail(callback.error().message);
  }
  if (!callback->error.empty()) {
    std::string message = "授权失败: " + callback->error;
    if (!callback->error_description.empty()) {
      message += " (" + callback->error_description + ")";
    }
    return fail(std::move(message));
  }
  return anthropic_exchange_code(config, start, callback->code, callback->state);
}

Result<Json> refresh_anthropic_token(const AnthropicOAuth& config, const std::string& refresh_token,
                                     const Json& entry) {
  if (refresh_token.empty()) {
    return fail("缺少 refresh token");
  }
  const Json body{{"grant_type", "refresh_token"},
                  {"client_id", config.client_id},
                  {"refresh_token", refresh_token}};
  Json token;
  std::string error;
  if (!post_json_request(config.token_url, body, token, error)) {
    return fail(std::move(error));
  }
  if (!token.contains("access_token") || !token["access_token"].is_string()) {
    return fail("刷新响应缺少 access_token");
  }
  Json updated = entry;
  updated["access"] = token["access_token"];
  if (token.contains("refresh_token") && token["refresh_token"].is_string()) {
    updated["refresh"] = token["refresh_token"];
  }
  if (token.contains("expires_in") && token["expires_in"].is_number()) {
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    updated["expires"] =
        now + static_cast<std::int64_t>(token["expires_in"].get<double>() * 1000) - 5 * 60 * 1000;
  }
  return updated;
}

Result<Json> refresh_oauth_entry(const std::string& provider, const Json& entry) {
  if (!entry.is_object() || entry.value("type", "") != "oauth") {
    return fail("不是 OAuth 凭据");
  }
  const std::string refresh = entry.value("refresh", "");
  if (refresh.empty()) {
    return fail("缺少 refresh token");
  }

  if (provider == "github-copilot" || provider == "copilot") {
    const std::string enterprise = entry.value("enterpriseUrl", "");
    auto endpoints = github_copilot_endpoints(enterprise);
    // 测试/自建代理可覆盖 token 端点。
    const std::string token_url = entry.value("copilotTokenUrl", "");
    if (!token_url.empty()) {
      endpoints.copilot_token_url = token_url;
    }
    auto refreshed = refresh_github_copilot(endpoints, refresh, enterprise);
    if (!refreshed) {
      return fail(refreshed.error().message);
    }
    return *refreshed;
  }

  if (provider == "anthropic" || provider == "claude") {
    AnthropicOAuth config;
    config.token_url = entry.value("tokenUrl", config.token_url);
    config.client_id = entry.value("clientId", config.client_id);
    return refresh_anthropic_token(config, refresh, entry);
  }

  const std::string token_url = entry.value("tokenUrl", "");
  const std::string client_id = entry.value("clientId", "");
  if (token_url.empty() || client_id.empty()) {
    return fail("OAuth 凭据缺少 refresh token / tokenUrl / clientId");
  }
  const std::string form = "grant_type=" + form_encode("refresh_token") +
                           "&refresh_token=" + form_encode(refresh) +
                           "&client_id=" + form_encode(client_id);
  Json token_json;
  std::string error;
  if (!post_form(token_url, {}, form, token_json, error)) {
    return fail(std::move(error));
  }
  if (!token_json.contains("access_token") || !token_json["access_token"].is_string()) {
    return fail("刷新响应缺少 access_token");
  }

  Json updated = entry;
  updated["access"] = token_json["access_token"];
  if (token_json.contains("refresh_token") && token_json["refresh_token"].is_string()) {
    updated["refresh"] = token_json["refresh_token"];
  }
  if (token_json.contains("expires_in") && token_json["expires_in"].is_number()) {
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    updated["expires"] =
        now + static_cast<std::int64_t>(token_json["expires_in"].get<double>() * 1000);
  }
  return updated;
}

std::string copilot_base_url(const std::string& token, const std::string& enterprise) {
  const std::size_t marker = token.find("proxy-ep=");
  if (marker != std::string::npos) {
    const std::size_t begin = marker + 9;
    const std::size_t end = token.find(';', begin);
    std::string proxy =
        token.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
    if (proxy.rfind("proxy.", 0) == 0) {
      proxy.replace(0, 6, "api.");
    }
    if (!proxy.empty()) {
      return "https://" + proxy;
    }
  }
  if (!enterprise.empty()) {
    return "https://copilot-api." + enterprise;
  }
  return "https://api.individual.githubcopilot.com";
}

} // namespace pi::auth
