#include "auth/oauth.hpp"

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

std::optional<Json> login_github_copilot(const OAuthEndpoints& endpoints, std::int64_t timeout_ms,
                                         const std::function<void(const DeviceCode&)>& on_device,
                                         bool wait_before_first_poll, std::string& error) {
  const std::string form =
      "client_id=" + form_encode(kCopilotClientId) + "&scope=" + form_encode("read:user");
  Json device_json;
  if (!post_form(endpoints.device_code_url, {}, form, device_json, error)) {
    return std::nullopt;
  }

  DeviceCode device;
  if (!device_json.contains("device_code") || !device_json["device_code"].is_string() ||
      !device_json.contains("user_code") || !device_json["user_code"].is_string() ||
      !device_json.contains("verification_uri") || !device_json["verification_uri"].is_string()) {
    error = "设备码响应缺少必要字段";
    return std::nullopt;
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
      return std::nullopt;
    }
    if (token_json.contains("access_token") && token_json["access_token"].is_string()) {
      Json credential;
      if (!copilot_exchange(endpoints, token_json["access_token"].get<std::string>(), "",
                            credential, error)) {
        return std::nullopt;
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
      error = "设备码已过期，请重新登录";
      return std::nullopt;
    }
    if (code == "access_denied") {
      error = "用户拒绝了授权";
      return std::nullopt;
    }
    error = "设备码登录失败: " + (code.empty() ? token_json.dump() : code);
    const std::string description = token_json.value("error_description", std::string{});
    if (!description.empty()) {
      error += ": " + description;
    }
    return std::nullopt;
  }

  error = "设备码登录超时";
  return std::nullopt;
}

std::optional<Json> refresh_github_copilot(const OAuthEndpoints& endpoints,
                                           const std::string& github_token,
                                           const std::string& enterprise, std::string& error) {
  Json credential;
  if (!copilot_exchange(endpoints, github_token, enterprise, credential, error)) {
    return std::nullopt;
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

std::optional<Json> refresh_oauth_entry(const std::string& provider, const Json& entry,
                                        std::string& error) {
  if (!entry.is_object() || entry.value("type", "") != "oauth") {
    error = "不是 OAuth 凭据";
    return std::nullopt;
  }
  const std::string refresh = entry.value("refresh", "");
  if (refresh.empty()) {
    error = "缺少 refresh token";
    return std::nullopt;
  }

  if (provider == "github-copilot" || provider == "copilot") {
    const std::string enterprise = entry.value("enterpriseUrl", "");
    auto endpoints = github_copilot_endpoints(enterprise);
    // 测试/自建代理可覆盖 token 端点。
    const std::string token_url = entry.value("copilotTokenUrl", "");
    if (!token_url.empty()) {
      endpoints.copilot_token_url = token_url;
    }
    auto refreshed = refresh_github_copilot(endpoints, refresh, enterprise, error);
    if (!refreshed) {
      return std::nullopt;
    }
    return refreshed;
  }

  const std::string token_url = entry.value("tokenUrl", "");
  const std::string client_id = entry.value("clientId", "");
  if (token_url.empty() || client_id.empty()) {
    error = "OAuth 凭据缺少 refresh token / tokenUrl / clientId";
    return std::nullopt;
  }
  const std::string form = "grant_type=" + form_encode("refresh_token") +
                           "&refresh_token=" + form_encode(refresh) +
                           "&client_id=" + form_encode(client_id);
  Json token_json;
  if (!post_form(token_url, {}, form, token_json, error)) {
    return std::nullopt;
  }
  if (!token_json.contains("access_token") || !token_json["access_token"].is_string()) {
    error = "刷新响应缺少 access_token";
    return std::nullopt;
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
