#include "cli/plugin_cli.hpp"

#include "config/paths.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

namespace pi::cli {

namespace {

std::filesystem::path plugin_root(bool local) {
  if (local) {
    return std::filesystem::current_path() / ".pith" / "plugins";
  }
  return config::default_agent_dir() / "plugins";
}

std::string shell_quote(std::string_view text) {
  std::string out{"'"};
  for (char c : text) {
    if (c == '\'') {
      out += "'\\''";
    } else {
      out.push_back(c);
    }
  }
  out.push_back('\'');
  return out;
}

bool is_git_source(std::string_view raw) {
  return raw.starts_with("file://") || raw.starts_with("http://") || raw.starts_with("https://") || raw.starts_with("ssh://") ||
         raw.starts_with("git@") || raw.ends_with(".git");
}

struct TempClone {
  std::filesystem::path path;
  ~TempClone() {
    if (!path.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(path, ec);
    }
  }
};

std::filesystem::path manifest_path_for(const std::string& raw) {
  std::filesystem::path path{raw};
  std::error_code ec;
  if (std::filesystem::is_directory(path, ec)) {
    return path / "pith-plugin.json";
  }
  return path;
}

int run_add(int argc, char** argv) {
  std::string raw;
  bool local = false;
  bool force = false;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-l" || arg == "--local") {
      local = true;
    } else if (arg == "--force") {
      force = true;
    } else if (raw.empty()) {
      raw = arg;
    } else {
      std::fprintf(stderr, "pith: 参数过多\n");
      return 2;
    }
  }
  if (raw.empty()) {
    std::fprintf(stderr, "pith: 用法: pith plugin add <path> [-l] [--force]\n");
    return 2;
  }

  TempClone clone;
  std::filesystem::path source;
  std::filesystem::path manifest_path;
  if (is_git_source(raw)) {
    clone.path = std::filesystem::temp_directory_path() /
                 ("pith-plugin-clone-" + std::to_string(std::rand()));
    const std::string command = "git clone --depth 1 " + shell_quote(raw) + " " +
                                shell_quote(clone.path.native()) + " >/dev/null 2>&1";
    if (std::system(command.c_str()) != 0) {
      std::fprintf(stderr, "pith: git clone 失败: %s\n", raw.c_str());
      return 1;
    }
    source = clone.path;
    manifest_path = clone.path / "pith-plugin.json";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(manifest_path, ec)) {
      for (const auto& entry : std::filesystem::directory_iterator(
               clone.path, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (entry.is_directory() &&
            std::filesystem::is_regular_file(entry.path() / "pith-plugin.json", ec)) {
          manifest_path = entry.path() / "pith-plugin.json";
          source = entry.path();
          break;
        }
      }
    }
  } else {
    source = std::filesystem::path{raw};
    manifest_path = manifest_path_for(raw);
  }

  auto manifest = plugin::load_manifest(manifest_path);
  if (!manifest) {
    std::fprintf(stderr, "pith: %s\n", manifest.error().message.c_str());
    return 1;
  }

  const auto destination = plugin_root(local) / manifest->name;
  std::error_code ec;
  if (std::filesystem::exists(destination, ec) && !force) {
    std::fprintf(stderr, "pith: 插件已存在: %s（使用 --force 覆盖）\n",
                 destination.native().c_str());
    return 1;
  }
  std::filesystem::remove_all(destination, ec);
  std::filesystem::create_directories(destination, ec);
  if (ec) {
    std::fprintf(stderr, "pith: 无法创建目录: %s\n", ec.message().c_str());
    return 1;
  }

  const auto source_dir =
      std::filesystem::is_directory(source, ec) ? source : manifest_path.parent_path();
  std::filesystem::copy(source_dir, destination,
                        std::filesystem::copy_options::recursive |
                            std::filesystem::copy_options::overwrite_existing,
                        ec);
  if (ec) {
    std::fprintf(stderr, "pith: 复制插件失败: %s\n", ec.message().c_str());
    return 1;
  }
  std::cout << "installed " << manifest->name << " -> " << destination.native() << '\n';
  return 0;
}

int run_remove(int argc, char** argv) {
  std::string name;
  bool local = false;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-l" || arg == "--local") {
      local = true;
    } else if (name.empty()) {
      name = arg;
    } else {
      std::fprintf(stderr, "pith: 参数过多\n");
      return 2;
    }
  }
  if (name.empty()) {
    std::fprintf(stderr, "pith: 用法: pith plugin remove <name> [-l]\n");
    return 2;
  }
  const auto destination = plugin_root(local) / name;
  std::error_code ec;
  if (!std::filesystem::exists(destination, ec)) {
    std::fprintf(stderr, "pith: 插件不存在: %s\n", name.c_str());
    return 1;
  }
  std::filesystem::remove_all(destination, ec);
  if (ec) {
    std::fprintf(stderr, "pith: 删除失败: %s\n", ec.message().c_str());
    return 1;
  }
  std::cout << "removed " << name << '\n';
  return 0;
}

int run_list(bool json) {
  const auto agent_dir = config::default_agent_dir();
  const auto project_dir = std::filesystem::current_path() / ".pith";
  const auto discovery = plugin::discover_plugins(agent_dir, project_dir, true, {}, true);
  std::cout << format_plugin_list(discovery, json);
  return 0;
}

void print_usage() {
  std::cout << "用法:\n"
               "  pith plugin list [--json]          列出插件\n"
               "  pith plugin add <path> [-l] [--force]\n"
               "                                     安装本地插件目录/清单\n"
               "  pith plugin remove <name> [-l]     删除插件\n"
               "  pith plugin --help                 显示帮助\n";
}

} // namespace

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
                             {"library", manifest.library.native()},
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
      if (!manifest.library.empty()) {
        out += "  library: " + manifest.library.native() + "\n";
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
  if (command == "add") {
    return run_add(argc, argv);
  }
  if (command == "remove" || command == "uninstall") {
    return run_remove(argc, argv);
  }
  std::fprintf(stderr, "pith: 未知 plugin 子命令: %s\n", command.c_str());
  print_usage();
  return 2;
}

} // namespace pi::cli
