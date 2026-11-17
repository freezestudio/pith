#include "auth/auth.hpp"
#include "auth/oauth.hpp"

#include "provider/types.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using pi::auth::OAuthEndpoints;
using pi::provider::Json;

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

struct HttpReply {
  int status = 200;
  std::string body;
};

std::string read_request(int client, std::string& method, std::string& path) {
  std::string data;
  char buffer[4096];
  std::size_t header_end = std::string::npos;
  while (true) {
    const ssize_t n = ::read(client, buffer, sizeof(buffer));
    if (n <= 0) {
      break;
    }
    data.append(buffer, static_cast<std::size_t>(n));
    header_end = data.find("\r\n\r\n");
    if (header_end != std::string::npos) {
      break;
    }
  }
  if (header_end == std::string::npos) {
    return data;
  }
  const std::string head = data.substr(0, header_end);
  const std::size_t first_space = head.find(' ');
  const std::size_t second_space =
      first_space == std::string::npos ? std::string::npos : head.find(' ', first_space + 1);
  if (first_space != std::string::npos && second_space != std::string::npos) {
    method = head.substr(0, first_space);
    path = head.substr(first_space + 1, second_space - first_space - 1);
  }
  std::size_t content_length = 0;
  std::string lower = head;
  for (char& c : lower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  const std::size_t key = lower.find("content-length:");
  if (key != std::string::npos) {
    content_length = static_cast<std::size_t>(std::strtoul(lower.c_str() + key + 15, nullptr, 10));
  }
  while (data.size() < header_end + 4 + content_length) {
    const ssize_t n = ::read(client, buffer, sizeof(buffer));
    if (n <= 0) {
      break;
    }
    data.append(buffer, static_cast<std::size_t>(n));
  }
  return data;
}

class LocalHttpServer {
public:
  explicit LocalHttpServer(std::vector<HttpReply> replies) : replies_(std::move(replies)) {
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::listen(fd_, 8) != 0) {
      return;
    }
    socklen_t length = sizeof(address);
    ::getsockname(fd_, reinterpret_cast<sockaddr*>(&address), &length);
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { run(); });
  }

  ~LocalHttpServer() {
    if (fd_ >= 0) {
      ::shutdown(fd_, SHUT_RDWR);
      ::close(fd_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  [[nodiscard]] int port() const { return port_; }

  [[nodiscard]] std::vector<std::string> requests() const {
    std::lock_guard lock(mutex_);
    return requests_;
  }

private:
  void run() {
    for (const auto& reply : replies_) {
      const int client = ::accept(fd_, nullptr, nullptr);
      if (client < 0) {
        return;
      }
      std::string method;
      std::string path;
      const std::string request = read_request(client, method, path);
      {
        std::lock_guard lock(mutex_);
        requests_.push_back(method + " " + path + "\n" + request);
      }
      std::string response = "HTTP/1.1 " + std::to_string(reply.status) + " X\r\n";
      response += "Content-Type: application/json\r\n";
      response += "Content-Length: " + std::to_string(reply.body.size()) + "\r\n";
      response += "Connection: close\r\n\r\n";
      response += reply.body;
      std::size_t sent = 0;
      while (sent < response.size()) {
        const ssize_t n = ::write(client, response.data() + sent, response.size() - sent);
        if (n <= 0) {
          break;
        }
        sent += static_cast<std::size_t>(n);
      }
      ::close(client);
    }
  }

  std::vector<HttpReply> replies_;
  mutable std::mutex mutex_;
  std::vector<std::string> requests_;
  int fd_ = -1;
  int port_ = 0;
  std::thread thread_;
};

OAuthEndpoints local_endpoints(int port) {
  const std::string base = "http://127.0.0.1:" + std::to_string(port);
  OAuthEndpoints endpoints;
  endpoints.device_code_url = base + "/login/device/code";
  endpoints.access_token_url = base + "/login/oauth/access_token";
  endpoints.copilot_token_url = base + "/copilot_internal/v2/token";
  return endpoints;
}

std::string copilot_token_body(std::int64_t expires_at) {
  return std::string{"{\"token\":\"copilot-token;proxy-ep=proxy.example.com;exp="} +
         std::to_string(expires_at) + ";\",\"expires_at\":" + std::to_string(expires_at) + "}";
}

void test_device_login() {
  LocalHttpServer server({
      {200,
       R"({"device_code":"dev-1","user_code":"ABCD-1234","verification_uri":"https://example.com/device","interval":0,"expires_in":60})"},
      {200, R"({"error":"authorization_pending"})"},
      {200, R"({"access_token":"gh-token","token_type":"bearer","scope":"read:user"})"},
      {200, copilot_token_body(1'800'000'000)},
  });

  bool notified = false;
  auto credential = pi::auth::login_github_copilot(
      local_endpoints(server.port()), 30'000,
      [&](const pi::auth::DeviceCode& device) {
        notified = device.user_code == "ABCD-1234" &&
                   device.verification_uri == "https://example.com/device";
      },
      false);
  check(credential.has_value(), "oauth: 设备码登录成功");
  check(notified, "oauth: 设备码回调");
  if (credential) {
    check(credential->value("type", "") == "oauth", "oauth: type");
    check(credential->value("access", std::string{}).find("copilot-token") != std::string::npos,
          "oauth: access token");
    check(credential->value("refresh", "") == "gh-token", "oauth: refresh token");
    check(credential->value("baseUrl", "") == "https://api.example.com", "oauth: base url");
    check(credential->value("expires", std::int64_t{0}) == 1'800'000'000LL * 1000 - 5 * 60 * 1000,
          "oauth: expires");
  }
  const auto requests = server.requests();
  check(requests.size() == 4, "oauth: 请求次数");
  if (requests.size() == 4) {
    check(requests[0].rfind("POST /login/device/code", 0) == 0, "oauth: device 请求");
    check(requests[1].find("grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code") !=
              std::string::npos,
          "oauth: device grant form");
    check(requests[3].rfind("GET /copilot_internal/v2/token", 0) == 0, "oauth: copilot GET");
    check(requests[3].find("Authorization: Bearer gh-token") != std::string::npos,
          "oauth: copilot bearer");
  }
}

void test_login_failure() {
  LocalHttpServer server({
      {200,
       R"({"device_code":"dev-2","user_code":"CODE","verification_uri":"https://example.com","interval":0,"expires_in":10})"},
      {200, R"({"error":"access_denied","error_description":"user said no"})"},
  });
  auto credential = pi::auth::login_github_copilot(local_endpoints(server.port()), 10'000, {}, false);
  check(!credential.has_value(), "oauth: 拒绝登录");
  check(credential.error().message.find("拒绝") != std::string::npos, "oauth: 拒绝错误信息");

  LocalHttpServer bad({
      {200,
       R"({"device_code":"d","user_code":"u","verification_uri":"https://e.com","interval":0,"expires_in":1})"},
      {200, R"({"error":"expired_token"})"},
  });
  credential = pi::auth::login_github_copilot(local_endpoints(bad.port()), 10'000, {}, false);
  check(!credential.has_value() && credential.error().message.find("过期") != std::string::npos,
        "oauth: 设备码过期");
}

void test_refresh() {
  LocalHttpServer server({{200, copilot_token_body(1'900'000'000)}});
  Json entry = Json::object();
  entry["type"] = "oauth";
  entry["access"] = "old";
  entry["refresh"] = "gh-token";
  entry["expires"] = 1;
  entry["enterpriseUrl"] = "";
  entry["copilotTokenUrl"] =
      "http://127.0.0.1:" + std::to_string(server.port()) + "/copilot_internal/v2/token";
  auto refreshed = pi::auth::refresh_oauth_entry("github-copilot", entry);
  check(refreshed.has_value(), "oauth: copilot 刷新");
  if (refreshed) {
    check(refreshed->value("refresh", "") == "gh-token", "oauth: 刷新保留 refresh");
    check(refreshed->value("expires", std::int64_t{0}) == 1'900'000'000LL * 1000 - 5 * 60 * 1000,
          "oauth: 刷新 expires");
  }

  LocalHttpServer generic({
      {200, R"({"access_token":"new-access","refresh_token":"new-refresh","expires_in":3600})"},
  });
  Json generic_entry = Json::object();
  generic_entry["type"] = "oauth";
  generic_entry["access"] = "old";
  generic_entry["refresh"] = "r1";
  generic_entry["tokenUrl"] = "http://127.0.0.1:" + std::to_string(generic.port()) + "/token";
  generic_entry["clientId"] = "client";
  auto generic_refreshed = pi::auth::refresh_oauth_entry("custom", generic_entry);
  check(generic_refreshed.has_value(), "oauth: 通用刷新");
  if (generic_refreshed) {
    check(generic_refreshed->value("access", "") == "new-access", "oauth: 通用 access");
    check(generic_refreshed->value("refresh", "") == "new-refresh", "oauth: 通用 refresh");
    check(generic_refreshed->value("expires", std::int64_t{0}) > 0, "oauth: 通用 expires");
  }
  const auto requests = generic.requests();
  if (!requests.empty()) {
    check(requests[0].find("grant_type=refresh_token") != std::string::npos, "oauth: 通用表单");
    check(requests[0].find("client_id=client") != std::string::npos, "oauth: 通用 client_id");
  }

  Json missing = Json::object();
  missing["type"] = "oauth";
  const auto missing_result = pi::auth::refresh_oauth_entry("custom", missing);
  check(!missing_result.has_value() &&
            missing_result.error().message.find("refresh token") != std::string::npos,
        "oauth: 缺少 refresh 报错");
}

void test_expiry_and_base_url() {
  Json entry = Json::object();
  entry["expires"] = 1'600'000'000; // 秒（2020 年）
  check(pi::auth::credential_expires_ms(entry) == 1'600'000'000'000LL, "oauth: 秒转毫秒");
  check(pi::auth::credential_expired(entry), "oauth: 已过期");
  entry["expires"] = 9'999'999'999'999LL;
  check(!pi::auth::credential_expired(entry), "oauth: 未过期");
  entry["expires"] = 0;
  check(!pi::auth::credential_expired(entry), "oauth: 无过期时间");

  check(pi::auth::copilot_base_url("x;proxy-ep=proxy.enterprise.githubcopilot.com;exp=1", "") ==
            "https://api.enterprise.githubcopilot.com",
        "oauth: proxy-ep");
  check(pi::auth::copilot_base_url("no-marker", "ghe.example.com") ==
            "https://copilot-api.ghe.example.com",
        "oauth: enterprise fallback");
  check(pi::auth::copilot_base_url("no-marker", "") == "https://api.individual.githubcopilot.com",
        "oauth: default base url");
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pith-oauth-test-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void write_file(const std::filesystem::path& path, std::string_view content) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void test_resolve_refreshes() {
  LocalHttpServer server({{200, R"({"access_token":"fresh","expires_in":3600})"}});
  TempDir dir;
  const std::string auth =
      std::string{"{\"custom\":{\"type\":\"oauth\",\"access\":\"old\",\"refresh\":\"r1\","
                  "\"clientId\":\"c1\",\"expires\":1,\"tokenUrl\":\"http://127.0.0.1:"} +
      std::to_string(server.port()) + "/token\"}}";
  write_file(dir.path / "auth.json", auth);

  const auto credential = pi::auth::resolve_auth_credential(dir.path, "custom");
  check(credential.has_value() && credential->key == "fresh" && credential->oauth,
        "oauth: 过期自动刷新");

  std::ifstream in(dir.path / "auth.json", std::ios::binary);
  const std::string updated{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  check(updated.find("fresh") != std::string::npos, "oauth: 刷新写回 auth.json");
}

} // namespace

int main() {
  test_device_login();
  test_login_failure();
  test_refresh();
  test_expiry_and_base_url();
  test_resolve_refreshes();
  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("oauth: all checks passed");
  return 0;
}
