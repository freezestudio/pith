#include "agent/tool.hpp"
#include "mcp/client.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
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
    path = std::filesystem::temp_directory_path() / ("pi-mcp-test-" + std::to_string(std::rand()));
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

std::string server_json(const std::string& extra) {
  return std::string{"{\"mcpServers\":{\"fake\":{\"command\":\""} + FAKE_MCP_SERVER + "\"" + extra +
         "}}}";
}

void test_mcp_stdio() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "mcp.json", server_json(",\"env\":{\"FAKE_MCP_ENV\":\"hello-mcp\"}"));

  std::vector<std::string> warnings;
  auto manager = pi::mcp::Manager::start(agent, dir.path, true, warnings);
  check(warnings.empty(), "mcp: 无启动警告");
  check(manager->tools().size() == 3, "mcp: 加载三个工具");

  auto* echo = find_tool(manager->tools(), "mcp__fake__echo");
  auto* fail = find_tool(manager->tools(), "mcp__fake__fail");
  auto* env = find_tool(manager->tools(), "mcp__fake__env");
  check(echo != nullptr, "mcp: echo 工具");
  check(fail != nullptr, "mcp: fail 工具");
  check(env != nullptr, "mcp: env 工具");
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
  manager->stop();
}

void test_config_merge() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "mcp.json", std::string{"{\"mcpServers\":{\"fake\":{\"command\":\""} +
                                     FAKE_MCP_SERVER +
                                     "\"},\"remote\":{\"url\":\"https://example.com/mcp\"}}}");

  std::vector<std::string> warnings;
  auto configs = pi::mcp::load_configs(agent, dir.path, warnings);
  check(configs.size() == 1 && configs[0].name == "fake", "mcp: 跳过 HTTP server");
  check(!warnings.empty() && warnings[0].find("HTTP") != std::string::npos, "mcp: HTTP 警告");

  write_file(dir.path / ".pi" / "mcp.json", R"json({"mcpServers":{"fake":{"enabled":false}}})json");
  warnings.clear();
  configs = pi::mcp::load_configs(agent, dir.path, warnings);
  check(configs.empty(), "mcp: 项目禁用 server");

  write_file(agent / "mcp.json", server_json(",\"enabled\":false"));
  write_file(dir.path / ".pi" / "mcp.json", R"json({"mcpServers":{"fake":{"enabled":true}}})json");
  warnings.clear();
  configs = pi::mcp::load_configs(agent, dir.path, warnings);
  check(configs.size() == 1, "mcp: 项目可重新启用");
}

} // namespace

int main() {
  std::srand(42);
  test_mcp_stdio();
  test_config_merge();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("mcp: all checks passed");
  return 0;
}
