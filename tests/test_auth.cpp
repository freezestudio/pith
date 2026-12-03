#include "auth/auth.hpp"

#include "auth/callback_server.hpp"
#include "auth/oauth.hpp"
#include "auth/pkce.hpp"
#include "session/store.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cctype>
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

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pith-auth-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void write_file(const std::filesystem::path& path, std::string_view content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void test_resolve() {
  TempDir dir;
  setenv("PITH_AUTH_TEST_KEY", "env-secret", 1);
  write_file(dir.path / "auth.json", R"json({
    "literal": {"type": "api_key", "key": "literal-secret"},
    "env": {"type": "api_key", "key": "$PITH_AUTH_TEST_KEY"},
    "braced": {"type": "api_key", "key": "${PITH_AUTH_TEST_KEY}"},
    "dollar": {"type": "api_key", "key": "$$literal"},
    "plain": "plain-secret",
    "oauth": {"type": "oauth", "access": "oauth-secret", "expires": 9999999999999},
    "expired": {"type": "oauth", "access": "old", "expires": 1},
    "empty": {"type": "api_key", "key": ""}
  })json");

  check(pi::auth::resolve_auth_key(dir.path, "literal").value_or("") == "literal-secret",
        "auth: literal");
  check(pi::auth::resolve_auth_key(dir.path, "env").value_or("") == "env-secret", "auth: $ENV");
  check(pi::auth::resolve_auth_key(dir.path, "braced").value_or("") == "env-secret", "auth: ${ENV}");
  check(pi::auth::resolve_auth_key(dir.path, "dollar").value_or("") == "$literal", "auth: $$");
  check(pi::auth::resolve_auth_key(dir.path, "plain").value_or("") == "plain-secret", "auth: plain");
  check(pi::auth::resolve_auth_key(dir.path, "oauth").value_or("") == "oauth-secret", "auth: oauth");
  check(!pi::auth::resolve_auth_key(dir.path, "expired").has_value(), "auth: expired oauth");
  check(!pi::auth::resolve_auth_key(dir.path, "empty").has_value(), "auth: empty");
  check(!pi::auth::resolve_auth_key(dir.path, "missing").has_value(), "auth: missing");
  unsetenv("PITH_AUTH_TEST_KEY");
}

} // namespace

namespace {

std::string read_http_request(int client) {
  std::string data;
  char buffer[2048];
  std::size_t header_end = std::string::npos;
  while (data.size() < 256 * 1024) {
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
  std::size_t content_length = 0;
  std::string lower = data.substr(0, header_end);
  for (char& c : lower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  if (const std::size_t key = lower.find("content-length:"); key != std::string::npos) {
    content_length = static_cast<std::size_t>(std::strtoul(data.c_str() + key + 15, nullptr, 10));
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

// 单次请求的 JSON HTTP 服务器，用于 token 端点。
class FakeJsonServer {
public:
  explicit FakeJsonServer(std::string body, int status = 200) : body_(std::move(body)),
                                                                 status_(status) {
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::listen(fd_, 4) != 0) {
      return;
    }
    socklen_t length = sizeof(address);
    ::getsockname(fd_, reinterpret_cast<sockaddr*>(&address), &length);
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { run(); });
  }

  ~FakeJsonServer() {
    if (fd_ >= 0) {
      ::shutdown(fd_, SHUT_RDWR);
      ::close(fd_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  [[nodiscard]] int port() const { return port_; }
  [[nodiscard]] std::string last_request() const {
    std::lock_guard lock(mutex_);
    return last_request_;
  }

private:
  void run() {
    const int client = ::accept(fd_, nullptr, nullptr);
    if (client < 0) {
      return;
    }
    {
      std::lock_guard lock(mutex_);
      last_request_ = read_http_request(client);
    }
    std::string response = "HTTP/1.1 " + std::to_string(status_) + " X\r\n";
    response += "Content-Type: application/json\r\n";
    response += "Content-Length: " + std::to_string(body_.size()) + "\r\n";
    response += "Connection: close\r\n\r\n";
    response += body_;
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

  int fd_ = -1;
  int port_ = 0;
  std::string body_;
  int status_ = 200;
  std::thread thread_;
  mutable std::mutex mutex_;
  std::string last_request_;
};

[[nodiscard]] std::string query_value(std::string_view url, std::string_view name) {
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
      return pi::auth::url_decode(pair.substr(eq + 1));
    }
    if (amp == std::string_view::npos) {
      break;
    }
    query.remove_prefix(amp + 1);
  }
  return {};
}

// 按 redirect_uri 连接本地回调服务器并发送 code/state。
void send_callback(std::string_view redirect_uri, std::string_view code, std::string_view state) {
  const std::size_t colon = redirect_uri.find(':', 7);
  const std::size_t slash = redirect_uri.find('/', colon + 1);
  const int port = std::atoi(std::string{redirect_uri.substr(colon + 1, slash - colon - 1)}.c_str());
  const std::string path = std::string{redirect_uri.substr(slash)};
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(static_cast<std::uint16_t>(port));
  if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
    const std::string request = "GET " + path + "?code=" + std::string{code} + "&state=" +
                                std::string{state} + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
    (void)::write(fd, request.data(), request.size());
    char buffer[256];
    (void)::read(fd, buffer, sizeof(buffer));
  }
  ::close(fd);
}

void test_auth_write_permissions() {
  TempDir dir;
  const auto result = pi::auth::save_auth_api_key(dir.path, "deepseek", "secret-key");
  check(result.has_value(), "auth: save_auth_api_key 成功");
  const auto path = dir.path / "auth.json";
  struct stat info {};
  check(::stat(path.c_str(), &info) == 0, "auth: auth.json 存在");
  check((info.st_mode & 0777) == 0600, "auth: auth.json 权限为 0600");
  check(!std::filesystem::exists(dir.path / "auth.json.tmp"), "auth: 无残留临时文件");

  // 覆盖写同样保持 0600。
  check(pi::auth::save_auth_api_key(dir.path, "openai", "second").has_value(),
        "auth: 覆盖写成功");
  check(::stat(path.c_str(), &info) == 0 && (info.st_mode & 0777) == 0600,
        "auth: 覆盖写仍为 0600");
  check(pi::auth::resolve_auth_key(dir.path, "deepseek").value_or("") == "secret-key",
        "auth: 覆盖写保留旧 provider");
}

void test_pkce() {
  const auto pair =
      pi::auth::pkce_pair_from_verifier("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk");
  check(pair.challenge == "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM", "auth: PKCE S256");
  check(pi::auth::base64url_encode("hello") == "aGVsbG8", "auth: base64url");
  const auto generated = pi::auth::generate_pkce_pair();
  check(generated.verifier.size() == 43 && generated.challenge.size() == 43,
        "auth: PKCE 长度");
  check(pi::auth::url_decode("a%20b+c") == "a b c", "auth: url decode");
}

void test_anthropic_login_start() {
  pi::auth::AnthropicOAuth config;
  config.authorize_url = "https://example.com/authorize";
  config.client_id = "client-1";
  config.scopes = "scope-a scope-b";
  const auto start = pi::auth::anthropic_login_start(config, "http://localhost:1234/callback");
  check(start.url.starts_with("https://example.com/authorize?"), "auth: 授权 URL");
  check(start.url.find("code_challenge_method=S256") != std::string::npos, "auth: PKCE 方法");
  check(start.url.find("redirect_uri=http%3A%2F%2Flocalhost%3A1234%2Fcallback") !=
            std::string::npos,
        "auth: redirect_uri 编码");
  check(query_value(start.url, "client_id") == "client-1", "auth: client_id");
  check(query_value(start.url, "scope") == "scope-a scope-b", "auth: scope");
  check(query_value(start.url, "state") == start.verifier && !start.verifier.empty(),
        "auth: state 使用 verifier");
  check(query_value(start.url, "code_challenge") ==
            pi::auth::pkce_pair_from_verifier(start.verifier).challenge,
        "auth: challenge 与 verifier 匹配");

  const auto from_url = pi::auth::anthropic_parse_redirect(
      start, "http://localhost:1234/callback?code=abc&state=" + start.state);
  check(from_url.code == "abc" && from_url.state == start.state, "auth: 解析回调 URL");
  const auto from_hash = pi::auth::anthropic_parse_redirect(start, "abc#state-x");
  check(from_hash.code == "abc" && from_hash.state == "state-x", "auth: 解析 code#state");
  const auto from_form = pi::auth::anthropic_parse_redirect(start, "code=abc&state=state-y");
  check(from_form.code == "abc" && from_form.state == "state-y", "auth: 解析 code= 形式");
  const auto bare = pi::auth::anthropic_parse_redirect(start, "  bare-code \n");
  check(bare.code == "bare-code" && bare.state == start.state, "auth: 裸授权码");
}

void test_callback_server() {
  auto server = pi::auth::OAuthCallbackServer::start("/callback", 0);
  check(server.has_value(), "auth: 回调服务器启动");
  if (!server) {
    return;
  }
  check((*server)->port() > 0, "auth: 回调端口");
  check((*server)->redirect_uri() ==
            "http://localhost:" + std::to_string((*server)->port()) + "/callback",
        "auth: redirect_uri");
  const std::string redirect = (*server)->redirect_uri();
  std::thread client([redirect] { send_callback(redirect, "abc123", "state-123"); });
  const auto callback = (*server)->wait(5000);
  client.join();
  check(callback.has_value(), "auth: 回调成功");
  if (callback) {
    check(callback->code == "abc123" && callback->state == "state-123", "auth: 回调参数");
  }
}

void test_anthropic_exchange() {
  FakeJsonServer token_server(
      R"({"access_token":"tok-1","refresh_token":"ref-1","expires_in":3600})");
  pi::auth::AnthropicOAuth config;
  config.token_url = "http://127.0.0.1:" + std::to_string(token_server.port()) + "/token";
  const auto start = pi::auth::anthropic_login_start(config, "http://localhost:9/callback");

  check(!pi::auth::anthropic_exchange_code(config, start, "code-1", "").has_value(),
        "auth: 空 state 拒绝");
  check(!pi::auth::anthropic_exchange_code(config, start, "code-1", "wrong-state").has_value(),
        "auth: state 不匹配拒绝");

  const auto entry = pi::auth::anthropic_exchange_code(config, start, "code-1", start.state);
  check(entry.has_value(), "auth: 换取 token");
  if (entry) {
    check(entry->value("type", "") == "oauth", "auth: token type");
    check(entry->value("access", "") == "tok-1", "auth: access token");
    check(entry->value("refresh", "") == "ref-1", "auth: refresh token");
    check(entry->value("oauth", "") == "anthropic", "auth: oauth 标记");
    check(entry->contains("expires"), "auth: 过期时间");
  }
  const std::string request = token_server.last_request();
  check(request.find("code_verifier") != std::string::npos, "auth: 请求包含 verifier");
  check(request.find("authorization_code") != std::string::npos, "auth: grant type");
  check(request.find("code-1") != std::string::npos, "auth: 请求包含授权码");

  const auto mismatch = pi::auth::anthropic_exchange_code(config, start, "code-1", "wrong-state");
  check(!mismatch.has_value(), "auth: state 不匹配");
}

void test_anthropic_refresh() {
  FakeJsonServer token_server(R"({"access_token":"tok-2","refresh_token":"ref-2","expires_in":60})");
  pi::auth::AnthropicOAuth config;
  config.token_url = "http://127.0.0.1:" + std::to_string(token_server.port()) + "/token";
  const pi::provider::Json entry{{"type", "oauth"},
                                       {"access", "old"},
                                       {"refresh", "ref-old"},
                                       {"oauth", "anthropic"},
                                       {"tokenUrl", config.token_url},
                                       {"clientId", config.client_id}};
  const auto refreshed = pi::auth::refresh_oauth_entry("anthropic", entry);
  check(refreshed.has_value(), "auth: anthropic 刷新");
  if (refreshed) {
    check(refreshed->value("access", "") == "tok-2", "auth: 刷新 access");
    check(refreshed->value("refresh", "") == "ref-2", "auth: 刷新 refresh");
    check(refreshed->value("tokenUrl", "") == config.token_url, "auth: 刷新保留 tokenUrl");
  }
  check(token_server.last_request().find("refresh_token") != std::string::npos,
        "auth: 刷新请求");
}

void test_anthropic_browser_login() {
  FakeJsonServer token_server(
      R"({"access_token":"browser-token","refresh_token":"browser-ref","expires_in":3600})");
  pi::auth::AnthropicOAuth config;
  config.callback_port = 0;
  config.token_url = "http://127.0.0.1:" + std::to_string(token_server.port()) + "/token";

  std::string authorize_url;
  std::thread callback_thread;
  const auto entry = pi::auth::login_anthropic_browser(
      config,
      [&](std::string_view url, std::string_view redirect_uri) {
        authorize_url = std::string{url};
        const std::string state = query_value(url, "state");
        const std::string redirect{redirect_uri};
        callback_thread = std::thread([redirect, state] {
          send_callback(redirect, "browser-code", state);
        });
      },
      5000);
  if (callback_thread.joinable()) {
    callback_thread.join();
  }
  check(entry.has_value(), "auth: 浏览器登录");
  if (entry) {
    check(entry->value("access", "") == "browser-token", "auth: 浏览器登录 token");
  }
  check(authorize_url.find("code_challenge=") != std::string::npos, "auth: 浏览器登录 URL");
  check(token_server.last_request().find("browser-code") != std::string::npos,
        "auth: 浏览器登录换 token");
}

void test_auth_cli() {
  TempDir dir;
  const char* old_agent = std::getenv("PITH_AGENT_DIR");
  const std::string saved_agent = old_agent == nullptr ? "" : old_agent;
  const auto agent = dir.path / "agent";
  const auto empty_agent = dir.path / "empty";
  write_file(agent / "auth.json", R"json({"deepseek":{"type":"api_key","key":"cli-test-key"}})json");
  setenv("PITH_AGENT_DIR", agent.c_str(), 1);

  auto run = [](std::vector<std::string> args) {
    std::vector<char*> argv;
    for (auto& arg : args) {
      argv.push_back(arg.data());
    }
    return pi::auth::run_auth_command(static_cast<int>(argv.size()), argv.data());
  };
  check(run({"auth", "check", "deepseek"}) == 0, "auth cli: 已配置 OK");
  check(run({"auth", "check", "no-such-provider"}) == 1, "auth cli: MISSING 退出码");

  // auth.json 缺失时指定 provider 不再提前返回 0，而是报告 MISSING。
  setenv("PITH_AGENT_DIR", empty_agent.c_str(), 1);
  check(run({"auth", "check", "deepseek"}) == 1, "auth cli: auth.json 缺失时 MISSING");
  check(run({"auth", "check"}) == 1, "auth cli: 无参数且无 auth.json 返回 1");

  const char* old_pith_key = std::getenv("PITH_API_KEY");
  const char* old_deepseek_key = std::getenv("DEEPSEEK_API_KEY");
  const bool had_pith_key = old_pith_key != nullptr;
  const bool had_deepseek_key = old_deepseek_key != nullptr;
  const std::string saved_pith_key = had_pith_key ? old_pith_key : "";
  const std::string saved_deepseek_key = had_deepseek_key ? old_deepseek_key : "";
  setenv("PITH_API_KEY", "env-test-key", 1);
  check(run({"auth", "check", "deepseek"}) == 0, "auth cli: PITH_API_KEY 计为已配置");
  unsetenv("PITH_API_KEY");
  setenv("DEEPSEEK_API_KEY", "env-test-key", 1);
  check(run({"auth", "check", "deepseek"}) == 0, "auth cli: provider env 计为已配置");
  if (had_pith_key) {
    setenv("PITH_API_KEY", saved_pith_key.c_str(), 1);
  } else {
    unsetenv("PITH_API_KEY");
  }
  if (had_deepseek_key) {
    setenv("DEEPSEEK_API_KEY", saved_deepseek_key.c_str(), 1);
  } else {
    unsetenv("DEEPSEEK_API_KEY");
  }

  if (old_agent != nullptr) {
    setenv("PITH_AGENT_DIR", saved_agent.c_str(), 1);
  } else {
    unsetenv("PITH_AGENT_DIR");
  }
}

} // namespace

int main() {
  test_resolve();
  test_auth_write_permissions();
  test_auth_cli();
  test_pkce();
  test_anthropic_login_start();
  test_callback_server();
  test_anthropic_exchange();
  test_anthropic_refresh();
  test_anthropic_browser_login();
  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("auth: all checks passed");
  return 0;
}
