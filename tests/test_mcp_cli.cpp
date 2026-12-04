#include "cli/mcp_cli.hpp"
#include "platform/process.hpp"
#include "mcp/client.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>


namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

using pi::provider::Json;

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pith-mcp-cli-test-" + std::to_string(pi::platform::process_id()) + "-" +
            std::to_string(std::rand()));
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

void test_upsert() {
  Json root = Json::parse(
      R"({"mcpServers":{"keep":{"command":"keep"},"old":{"command":"old","enabled":false,"custom":1}},"other":true})");

  pi::cli::McpServerDraft draft;
  draft.command = "npx";
  draft.args = {"-y", "server"};
  draft.env = {{"TOKEN", "$TOKEN"}};
  draft.headers = {{"Authorization", "Bearer x"}};
  root = pi::cli::upsert_mcp_server(std::move(root), "added", draft);

  check(root["other"] == true, "mcp cli: 保留其他根字段");
  check(root["mcpServers"].contains("keep"), "mcp cli: 保留其他 server");
  check(root["mcpServers"]["added"]["command"] == "npx", "mcp cli: command");
  check(root["mcpServers"]["added"]["args"].size() == 2, "mcp cli: args");
  check(root["mcpServers"]["added"]["env"]["TOKEN"] == "$TOKEN", "mcp cli: env");
  check(root["mcpServers"]["added"]["headers"]["Authorization"] == "Bearer x", "mcp cli: headers");

  pi::cli::McpServerDraft url;
  url.url = "https://example.com/mcp";
  root = pi::cli::upsert_mcp_server(std::move(root), "old", url);
  check(root["mcpServers"]["old"]["url"] == "https://example.com/mcp", "mcp cli: 替换为 url");
  check(!root["mcpServers"]["old"].contains("command"), "mcp cli: 移除旧 command");
  check(root["mcpServers"]["old"]["enabled"] == false, "mcp cli: 保留 enabled");
  check(root["mcpServers"]["old"]["custom"] == 1, "mcp cli: 保留自定义字段");
}

void test_erase() {
  Json root = Json::parse(R"({"mcpServers":{"a":{"command":"x"},"b":{"command":"y"}}})");
  check(pi::cli::erase_mcp_server(root, "a"), "mcp cli: 删除存在项");
  check(!root["mcpServers"].contains("a"), "mcp cli: 删除生效");
  check(!pi::cli::erase_mcp_server(root, "missing"), "mcp cli: 删除缺失项");
  check(root["mcpServers"].contains("b"), "mcp cli: 删除后保留其他项");

  Json empty = Json::object();
  check(!pi::cli::erase_mcp_server(empty, "a"), "mcp cli: 空根对象");
}

void test_load_all() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "mcp.json",
             R"({"mcpServers":{"on":{"command":"x"},"off":{"command":"y","enabled":false}}})");
  write_file(dir.path / ".pi" / "mcp.json", R"({"mcpServers":{"off":{"enabled":true}}})");

  std::vector<std::string> warnings;
  const auto all = pi::mcp::load_all_configs(agent, dir.path / ".pi", warnings, true);
  check(all.size() == 2, "mcp cli: load_all 保留 disabled");
  bool has_off = false;
  bool has_on = false;
  for (const auto& config : all) {
    check(!config.source.empty(), "mcp cli: source 路径");
    if (config.name == "off") {
      has_off = true;
      check(config.enabled, "mcp cli: 项目重新启用");
    }
    if (config.name == "on") {
      has_on = true;
    }
  }
  check(has_off && has_on, "mcp cli: load_all 名称");

  const auto enabled = pi::mcp::load_configs(agent, dir.path / ".pi", warnings, true);
  check(enabled.size() == 2, "mcp cli: load_configs 只返回 enabled");
}

} // namespace

int main() {
  test_upsert();
  test_erase();
  test_load_all();
  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("mcp cli: all checks passed");
  return 0;
}
