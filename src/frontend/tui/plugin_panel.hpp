#pragma once

// `/plugins` 面板的行格式化：纯逻辑，便于测试。

#include "plugin/host.hpp"
#include "plugin/manifest.hpp"
#include "plugin/signature.hpp"

#include <string>
#include <vector>

namespace pi::tui {

enum class PanelTone { Normal, Accent, Dim, Success, Warning, Error };

struct PanelLine {
  std::string text;
  PanelTone tone = PanelTone::Normal;
};

[[nodiscard]] std::vector<PanelLine>
build_plugin_panel(const plugin::PluginDiscovery& discovery, const plugin::TrustStore& trust,
                   const std::vector<plugin::PluginHookRecord>& hooks);

} // namespace pi::tui
