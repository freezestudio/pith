#pragma once

// `pith plugin` 子命令：查看已安装插件。

#include "plugin/manifest.hpp"
#include "plugin/signature.hpp"

#include <string>

namespace pi::cli {

[[nodiscard]] std::string format_plugin_list(const plugin::PluginDiscovery& discovery, bool json,
                                             const plugin::TrustStore* trust = nullptr);

// 插件体检：签名、sha256、能力与清单问题；warnings/errors 返回计数。
[[nodiscard]] std::string format_plugin_doctor(const plugin::PluginDiscovery& discovery,
                                               const plugin::TrustStore& trust, bool json,
                                               int& warnings, int& errors);

// argv[0] == "plugin"。
int run_plugin_command(int argc, char** argv);

} // namespace pi::cli
