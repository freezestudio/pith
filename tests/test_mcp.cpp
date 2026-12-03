#include "tool_api/tool.hpp"
#include "mcp/client.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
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

using pi::agent::Json;
using pi::agent::ToolContext;

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-mcp-test-" + std::to_string(::getpid()) + "-" + std::to_string(std::rand()));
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

pi::agent::Tool* find_tool(const std::vector<std::shared_ptr<pi::agent::Tool>>& tools,
                           const std::string& name) {
  for (const auto& tool : tools) {
    if (tool->name() == name) {
      return tool.get();
    }
  }
  return nullptr;
}

struct HttpReply {
  int status = 200;
  std::string body;
  std::string headers;
};

std::string read_http_request(int client) {
  std::string data;
  char buffer[4096];
  while (data.find("\r\n\r\n") == std::string::npos) {
    const ssize_t n = ::read(client, buffer, sizeof(buffer));
    if (n <= 0) {
      return data;
    }
    data.append(buffer, static_cast<std::size_t>(n));
    if (data.size() > 4 * 1024 * 1024) {
      return data;
    }
  }
  const std::size_t header_end = data.find("\r\n\r\n") + 4;
  std::size_t content_length = 0;
  std::string lower = data.substr(0, header_end);
  for (char& c : lower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  const std::size_t key = lower.find("content-length:");
  if (key != std::string::npos) {
    content_length = static_cast<std::size_t>(std::strtoul(data.c_str() + key + 15, nullptr, 10));
  }
  while (data.size() < header_end + content_length) {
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
  [[nodiscard]] std::size_t request_count() const { return request_count_; }

private:
  void run() {
    for (const auto& reply : replies_) {
      const int client = ::accept(fd_, nullptr, nullptr);
      if (client < 0) {
        return;
      }
      (void)read_http_request(client);
      ++request_count_;
      std::string response = "HTTP/1.1 " + std::to_string(reply.status) + " X\r\n";
      if (reply.headers.find("Content-Type:") == std::string::npos) {
        response += "Content-Type: application/json\r\n";
      }
      if (!reply.headers.empty()) {
        response += reply.headers;
      }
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

  int fd_ = -1;
  int port_ = 0;
  std::vector<HttpReply> replies_;
  std::thread thread_;
  std::atomic_size_t request_count_{0};
};

std::string server_json(const std::string& extra) {
  return std::string{"{\"mcpServers\":{\"fake\":{\"command\":\""} + FAKE_MCP_SERVER + "\"" + extra +
         "}}}";
}

void test_mcp_stdio() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "mcp.json", server_json(",\"env\":{\"FAKE_MCP_ENV\":\"hello-mcp\"}"));

  std::vector<std::string> warnings;
  auto manager = pi::mcp::Manager::start(agent, dir.path / ".pi", true, warnings);
  check(warnings.empty(), "mcp: 无启动警告");
  check(manager->tools().size() == 6, "mcp: 加载工具与 resource 工具");

  auto* echo = find_tool(manager->tools(), "mcp__fake__echo");
  auto* fail = find_tool(manager->tools(), "mcp__fake__fail");
  auto* env = find_tool(manager->tools(), "mcp__fake__env");
  auto* list_resources = find_tool(manager->tools(), "list_mcp_resources");
  auto* list_templates = find_tool(manager->tools(), "list_mcp_resource_templates");
  auto* read_resource = find_tool(manager->tools(), "read_mcp_resource");
  check(echo != nullptr, "mcp: echo 工具");
  check(fail != nullptr, "mcp: fail 工具");
  check(env != nullptr, "mcp: env 工具");
  check(echo != nullptr && echo->exposure() == pi::agent::ToolExposure::Deferred,
        "mcp: 工具默认 deferred");
  check(echo != nullptr && echo->namespace_name() == "mcp__fake", "mcp: 工具命名空间");
  check(list_resources != nullptr &&
            list_resources->exposure() == pi::agent::ToolExposure::Direct,
        "mcp: resource 工具直接声明");
  check(list_resources != nullptr, "mcp: list resources 工具");
  check(list_templates != nullptr, "mcp: resource templates 工具");
  check(read_resource != nullptr, "mcp: read resource 工具");
  if (echo != nullptr) {
    check(echo->description() == "Echo text", "mcp: 工具描述");
    check(echo->parameters().value("type", "") == "object", "mcp: inputSchema");
    const auto result = echo->execute(Json::parse(R"({"text":"hi"})"), ToolContext{});
    check(!result.is_error && result.text == "echo: hi", "mcp: tools/call echo");
  }
  if (fail != nullptr) {
    const auto result = fail->execute(Json::object(), ToolContext{});
    check(result.is_error && result.text == "boom", "mcp: isError");
  }
  if (env != nullptr) {
    const auto result = env->execute(Json::object(), ToolContext{});
    check(!result.is_error && result.text == "hello-mcp", "mcp: env 传递");
  }
  if (list_resources != nullptr) {
    const auto result = list_resources->execute(Json::object(), ToolContext{});
    check(!result.is_error && result.text.find("file:///a.txt") != std::string::npos,
          "mcp: resources/list");
  }
  if (list_templates != nullptr) {
    const auto result = list_templates->execute(Json::object(), ToolContext{});
    check(!result.is_error && result.text.find("file:///{path}") != std::string::npos,
          "mcp: resources/templates/list");
  }
  if (read_resource != nullptr) {
    const auto result = read_resource->execute(
        Json::parse(R"({"server":"fake","uri":"file:///a.txt"})"), ToolContext{});
    check(!result.is_error && result.text == "resource body", "mcp: resources/read");
  }

  check(manager->prompts().size() == 2, "mcp: 加载 prompts");
  const auto* greet = [&]() -> const pi::mcp::PromptInfo* {
    for (const auto& prompt : manager->prompts()) {
      if (prompt.name == "greet") {
        return &prompt;
      }
    }
    return nullptr;
  }();
  check(greet != nullptr, "mcp: greet prompt");
  if (greet != nullptr) {
    check(greet->server == "fake", "mcp: prompt server");
    check(greet->command == "mcp__fake__greet", "mcp: prompt 命令名");
    check(greet->arguments.size() == 2 && greet->arguments[0].name == "who" &&
              greet->arguments[0].required,
          "mcp: prompt 参数");
  }

  const auto greeting =
      manager->get_prompt("fake", "greet", Json{{"who", "Ada"}, {"style", "brief"}});
  check(greeting.has_value(), "mcp: prompts/get 成功");
  if (greeting) {
    check(greeting->find("<mcp_prompt") != std::string::npos, "mcp: prompt 包装");
    check(greeting->find("Hello Ada (brief)") != std::string::npos, "mcp: prompt 参数替换");
    check(greeting->find("[assistant]") != std::string::npos, "mcp: prompt 多 role");
  }
  const auto noargs = manager->get_prompt("fake", "noargs", Json::object());
  check(noargs.has_value() && noargs->find("no-args-prompt") != std::string::npos,
        "mcp: 无参数 prompt");
  const auto unknown = manager->get_prompt("missing", "greet", Json::object());
  check(!unknown.has_value() &&
            unknown.error().message.find("未知 MCP server") != std::string::npos,
        "mcp: 未知 server 报错");

  manager->stop();
}

void test_mcp_string_request_id() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "mcp.json",
             server_json(",\"env\":{\"PITH_FAKE_STRING_ID\":\"1\"}"));
  std::vector<std::string> warnings;
  auto manager = pi::mcp::Manager::start(agent, dir.path / ".pi", true, warnings);
  check(warnings.empty(), "mcp string id: 无启动警告");
  auto* echo = find_tool(manager->tools(), "mcp__fake__echo");
  check(echo != nullptr, "mcp string id: 加载 echo");
  if (echo != nullptr) {
    const auto result = echo->execute(Json{{"text", "hi"}}, ToolContext{});
    check(!result.is_error && result.text == "echo: hi", "mcp string id: 字符串 id 可匹配");
  }
}

void test_config_merge() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "mcp.json", std::string{"{\"mcpServers\":{\"fake\":{\"command\":\""} +
                                     FAKE_MCP_SERVER +
                                     "\"},\"remote\":{\"url\":\"https://example.com/mcp\"}}}");

  std::vector<std::string> warnings;
  auto configs = pi::mcp::load_configs(agent, dir.path / ".pi", warnings);
  check(configs.size() == 2, "mcp: 加载 stdio + HTTP server");
  bool has_remote = false;
  for (const auto& config : configs) {
    if (config.name == "remote" && config.url == "https://example.com/mcp") {
      has_remote = true;
    }
  }
  check(has_remote, "mcp: HTTP url 配置");
  check(warnings.empty(), "mcp: 不再跳过 HTTP");

  write_file(dir.path / ".pi" / "mcp.json", R"json({"mcpServers":{"fake":{"enabled":false}}})json");
  warnings.clear();
  configs = pi::mcp::load_configs(agent, dir.path / ".pi", warnings);
  check(configs.size() == 1 && configs[0].name == "remote", "mcp: 项目禁用 stdio server");

  write_file(agent / "mcp.json", server_json(",\"enabled\":false"));
  write_file(dir.path / ".pi" / "mcp.json", R"json({"mcpServers":{"fake":{"enabled":true}}})json");
  warnings.clear();
  configs = pi::mcp::load_configs(agent, dir.path / ".pi", warnings);
  check(configs.size() == 1, "mcp: 项目可重新启用");
}

void test_mcp_http() {
  const std::string initialize =
      R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2024-11-05","capabilities":{"tools":{}},"serverInfo":{"name":"remote","version":"1"}}})";
  const std::string tools_list =
      "event: message\n"
      R"(data: {"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"remote_echo","description":"Remote echo","inputSchema":{"type":"object","properties":{"text":{"type":"string"}}}}]}})"
      "\n\n";
  const std::string call =
      "event: message\n"
      R"(data: {"jsonrpc":"2.0","id":3,"result":{"content":[{"type":"text","text":"remote: hi"}],"isError":false}})"
      "\n\n";

  LocalHttpServer server({
      HttpReply{200, initialize, "Content-Type: application/json\r\nMcp-Session-Id: sess-1\r\n"},
      HttpReply{202, "", ""},
      HttpReply{200, tools_list, "Content-Type: text/event-stream\r\n"},
      HttpReply{200, call, "Content-Type: text/event-stream\r\n"},
  });

  TempDir dir;
  const auto agent = dir.path / "agent";
  const std::string config =
      std::string{"{\"mcpServers\":{\"remote\":{\"url\":\"http://127.0.0.1:"} +
      std::to_string(server.port()) + "/mcp\"}}}";
  write_file(agent / "mcp.json", config);

  std::vector<std::string> warnings;
  auto manager = pi::mcp::Manager::start(agent, dir.path / ".pi", true, warnings);
  check(warnings.empty(), "mcp http: 无警告");
  check(manager->tools().size() == 1, "mcp http: 加载工具");
  auto* tool = find_tool(manager->tools(), "mcp__remote__remote_echo");
  check(tool != nullptr, "mcp http: 工具名");
  if (tool != nullptr) {
    const auto result = tool->execute(Json::parse(R"({"text":"hi"})"), ToolContext{});
    check(!result.is_error && result.text == "remote: hi", "mcp http: 调用结果");
  }
  manager->stop();
  check(server.request_count() == 4, "mcp http: 请求次数");
}

} // namespace

void test_call_result_conversion() {
  Json result = Json::parse(R"({
    "content": [
      {"type": "text", "text": "第一段"},
      {"type": "image", "data": "AAAA", "mimeType": "image/png"},
      {"type": "resource_link", "name": "docs", "uri": "file:///tmp/docs"}
    ],
    "structuredContent": {"count": 3}
  })");
  const auto call = pi::mcp::convert_call_result(result);
  check(call.text.find("第一段") != std::string::npos, "mcp convert: 文本");
  check(call.text.find("docs") != std::string::npos, "mcp convert: resource_link");
  check(call.text.find("[image: image/png]") != std::string::npos, "mcp convert: 图片占位");
  check(call.content.size() == 2, "mcp convert: 文本 + 图片块");
  if (call.content.size() == 2) {
    check(call.content[0]["type"] == "text", "mcp convert: 文本块在前");
    check(call.content[1]["type"] == "image" && call.content[1]["data"] == "AAAA",
          "mcp convert: 图片数据保留");
  }
  check(call.details.contains("structuredContent") &&
            call.details["structuredContent"]["count"] == 3,
        "mcp convert: structuredContent 进 details");

  Json error = Json::parse(R"({"content":[{"type":"text","text":"boom"}],"isError":true})");
  check(pi::mcp::convert_call_result(error).is_error, "mcp convert: isError");

  std::string huge(30 * 1024, 'x');
  Json long_result = Json{{"content", Json::array({Json{{"type", "text"}, {"text", huge}}})}};
  const auto truncated = pi::mcp::convert_call_result(long_result);
  check(truncated.details.value("truncated", false), "mcp convert: 超长标记 truncated");
  check(truncated.text.find("完整输出已写入") != std::string::npos,
        "mcp convert: 截断提示带完整路径");
  check(!truncated.details.value("fullOutputPath", std::string{}).empty(),
        "mcp convert: fullOutputPath");
  if (truncated.details.contains("fullOutputPath")) {
    const auto path = truncated.details["fullOutputPath"].get<std::string>();
    std::ifstream in(path, std::ios::binary);
    const std::string saved((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    check(saved.size() == huge.size(), "mcp convert: 完整输出落盘");
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }

  check(pi::mcp::mcp_tool_name("my server", "tool/name") ==
            "mcp__my_server__tool_name",
        "mcp name: 非法字符规范化");
  const std::string long_a = pi::mcp::mcp_tool_name(
      std::string(40, 's'), std::string(40, 'a'));
  const std::string long_b = pi::mcp::mcp_tool_name(
      std::string(40, 's'), std::string(40, 'b'));
  check(long_a.size() <= 64 && long_a.starts_with("mcp__"), "mcp name: 限长");
  check(long_a != long_b, "mcp name: 截断后仍区分");
}

void test_http_url_policy() {
  pi::mcp::ServerConfig config;
  config.name = "insecure";
  config.url = "http://example.com/mcp";
  std::vector<std::string> warnings;
  auto client = pi::mcp::Client::start(config, warnings);
  check(!client, "mcp http: 非 loopback 明文 URL 被拒绝");
  check(!warnings.empty() && warnings[0].find("https") != std::string::npos,
        "mcp http: 拒绝原因提示 https");

  config.url = "file:///tmp/mcp.sock";
  warnings.clear();
  client = pi::mcp::Client::start(config, warnings);
  check(!client, "mcp http: 非 http(s) scheme 被拒绝");
  check(!warnings.empty() && warnings[0].find("http/https") != std::string::npos,
        "mcp http: scheme 错误提示");
}

int main() {
  std::srand(42);
  test_mcp_stdio();
  test_mcp_string_request_id();
  test_config_merge();
  test_mcp_http();
  test_http_url_policy();
  test_call_result_conversion();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("mcp: all checks passed");
  return 0;
}
