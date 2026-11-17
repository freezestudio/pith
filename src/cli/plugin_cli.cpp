#include "cli/plugin_cli.hpp"

#include "config/paths.hpp"

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>

namespace pi::cli {

std::string format_plugin_list(const plugin::PluginDiscovery& discovery, bool json) {
  if (json) {
    Json plugins = Json::array();
    for (const auto& manifest : discovery.plugins) {
      Json tools = Json::array();
      for (const auto& tool : manifest.tools) {
        tools.push_back(tool.name);
      }
      plugins.push_back(Json{{"name", manifest.name},
                                       {"version", manifest.version},
                                       {"apiVersion", manifest.api_version},
                                       {"command", manifest.command},
                                       {"args", manifest.args},
                                       {"capabilities", manifest.capabilities},
                                       {"tools", std::move(tools)},
                                       {"source", manifest.source.native()}});
    }
    Json out = Json{{"plugins", std::move(plugins)}};
    if (!discovery.warnings.empty()) {
      out["warnings"] = discovery.warnings;
    }
    return out.dump(2) + "\n";
  }

  std::string out;
  if (discovery.plugins.empty()) {
    out = "没有已安装的插件\n";
  } else {
    for (const auto& manifest : discovery.plugins) {
      out += manifest.name + " " + manifest.version + "  api=" +
             std::to_string(manifest.api_version) + "\n";
      out += "  source: " + manifest.source.native() + "\n";
      if (!manifest.command.empty()) {
        out += "  command: " + manifest.command + "\n";
      }
      for (const auto& capability : manifest.capabilities) {
        out += "  capability: " + capability + "\n";
      }
      for (const auto& tool : manifest.tools) {
        out += "  tool: " + tool.name;
        if (!tool.description.empty()) {
          out += "  " + tool.description;
        }
        out += "\n";
      }
    }
  }
  for (const auto& warning : discovery.warnings) {
    out += "warning: " + warning + "\n";
  }
  return out;
}

namespace {

int run_list(bool json) {
  const auto agent_dir = config::default_agent_dir();
  const auto project_dir = std::filesystem::current_path() / ".pith";
  const auto discovery = plugin::discover_plugins(agent_dir, project_dir, true, {}, true);
  std::cout << format_plugin_list(discovery, json);
  return 0;
}

void print_usage() {
  std::cout << "用法:\n"
               "  pith plugin list [--json]   列出插件\n"
               "  pith plugin --help          显示帮助\n";
}

} // namespace

int run_plugin_command(int argc, char** argv) {
  if (argc < 2) {
    print_usage();
    return 2;
  }
  const std::string command = argv[1];
  if (command == "--help" || command == "-h" || command == "help") {
    print_usage();
    return 0;
  }
  if (command == "list") {
    bool json = false;
    for (int i = 2; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "--json") {
        json = true;
      } else {
        std::fprintf(stderr, "pith: 未知参数: %s\n", arg.c_str());
        return 2;
      }
    }
    return run_list(json);
  }
  std::fprintf(stderr, "pith: 未知 plugin 子命令: %s\n", command.c_str());
  print_usage();
  return 2;
}

} // namespace pi::cli
