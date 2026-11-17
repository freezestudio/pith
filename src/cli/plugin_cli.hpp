#pragma once

// `pith plugin` 子命令：查看已安装插件。

#include "plugin/manifest.hpp"

#include <string>

namespace pi::cli {

[[nodiscard]] std::string format_plugin_list(const plugin::PluginDiscovery& discovery, bool json);

// argv[0] == "plugin"。
int run_plugin_command(int argc, char** argv);

} // namespace pi::cli
