#include "cli/plugin_cli.hpp"

#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

} // namespace

int main() {
  pi::plugin::PluginDiscovery discovery;
  pi::plugin::PluginManifest manifest;
  manifest.name = "demo";
  manifest.version = "1.2.3";
  manifest.command = "demo-plugin";
  manifest.capabilities = {"tool"};
  manifest.tools.push_back(pi::plugin::PluginToolSpec{"echo", "Echo text", pi::Json::object()});
  manifest.source = "/tmp/pith-plugin.json";
  discovery.plugins.push_back(manifest);

  const std::string text = pi::cli::format_plugin_list(discovery, false);
  check(text.find("demo 1.2.3") != std::string::npos, "plugin cli: 名称/版本");
  check(text.find("tool: echo") != std::string::npos, "plugin cli: 工具");

  const std::string json = pi::cli::format_plugin_list(discovery, true);
  check(json.find("\"plugins\"") != std::string::npos, "plugin cli: json");
  check(json.find("\"name\": \"demo\"") != std::string::npos, "plugin cli: json 名称");

  pi::plugin::PluginDiscovery empty;
  check(pi::cli::format_plugin_list(empty, false).find("没有") != std::string::npos,
        "plugin cli: 空列表");

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("plugin_cli: all checks passed");
  return 0;
}
