#include "frontend/tui/plugin_panel.hpp"

#include <cstddef>

namespace pi::tui {

namespace {

std::string join(const std::vector<std::string>& values) {
  std::string out;
  for (const auto& value : values) {
    if (!out.empty()) {
      out += ", ";
    }
    out += value;
  }
  return out;
}

} // namespace

std::vector<PanelLine> build_plugin_panel(const plugin::PluginDiscovery& discovery,
                                          const plugin::TrustStore& trust,
                                          const std::vector<plugin::PluginHookRecord>& hooks) {
  std::vector<PanelLine> lines;
  lines.push_back(PanelLine{"插件（" + std::to_string(discovery.plugins.size()) + "）",
                            PanelTone::Accent});
  for (const auto& warning : discovery.warnings) {
    lines.push_back(PanelLine{"error: " + warning, PanelTone::Error});
  }
  if (discovery.plugins.empty()) {
    lines.push_back(PanelLine{"  没有已安装的插件", PanelTone::Dim});
  }

  for (const auto& manifest : discovery.plugins) {
    const bool native = !manifest.library.empty();
    const auto check = plugin::check_signature(manifest, trust);
    PanelTone tone = PanelTone::Normal;
    if (check.state == plugin::SignatureState::Valid) {
      tone = PanelTone::Success;
    } else if (check.state == plugin::SignatureState::Unsigned) {
      tone = native ? PanelTone::Error : PanelTone::Warning;
    } else {
      tone = PanelTone::Error;
    }
    std::string header = "  " + manifest.name + " " + manifest.version +
                         (native ? " [native]" : " [process]") + "  signature=";
    header += plugin::to_string(check.state);
    if (!check.key_id.empty()) {
      header += " (" + check.key_id + ")";
    }
    lines.push_back(PanelLine{std::move(header), tone});

    std::vector<std::string> meta;
    if (!manifest.capabilities.empty()) {
      meta.push_back("capabilities=" + join(manifest.capabilities));
    }
    if (!manifest.tools.empty()) {
      std::vector<std::string> names;
      names.reserve(manifest.tools.size());
      for (const auto& tool : manifest.tools) {
        names.push_back(tool.name);
      }
      meta.push_back("tools=" + join(names));
    }
    if (!meta.empty()) {
      lines.push_back(PanelLine{"    " + join(meta), PanelTone::Dim});
    }
  }

  if (!hooks.empty()) {
    const std::size_t shown = hooks.size() > 10 ? 10 : hooks.size();
    lines.push_back(
        PanelLine{"最近钩子（" + std::to_string(hooks.size()) + "，显示最近 " +
                      std::to_string(shown) + "）",
                  PanelTone::Accent});
    for (std::size_t i = hooks.size() - shown; i < hooks.size(); ++i) {
      const auto& hook = hooks[i];
      std::string text = "  " + hook.hook + " " + hook.plugin + " " + hook.action;
      if (!hook.fields.empty()) {
        text += " [" + join(hook.fields) + "]";
      }
      text += "  " + std::to_string(hook.duration_us / 1000) + "ms";
      if (!hook.detail.empty()) {
        text += "  " + hook.detail;
      }
      lines.push_back(PanelLine{std::move(text),
                                hook.action == "error" ? PanelTone::Error : PanelTone::Warning});
    }
  }

  return lines;
}

} // namespace pi::tui
