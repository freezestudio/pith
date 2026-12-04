#include "plugin/status.hpp"
#include "base/fs.hpp"

namespace pi::plugin {

Json hook_record_json(const PluginHookRecord& hook) {
  return Json{{"hook", hook.hook},
              {"plugin", hook.plugin},
              {"action", hook.action},
              {"fields", hook.fields},
              {"detail", hook.detail},
              {"durationUs", hook.duration_us}};
}

Json plugin_status_json(const PluginDiscovery& discovery, const TrustStore& trust,
                        const std::vector<PluginHookRecord>& hooks,
                        std::uint64_t dropped_events) {
  Json plugins = Json::array();
  for (const auto& manifest : discovery.plugins) {
    const auto check = check_signature(manifest, trust);
    Json tools = Json::array();
    for (const auto& tool : manifest.tools) {
      tools.push_back(tool.name);
    }
    plugins.push_back(Json{
        {"name", manifest.name},
        {"version", manifest.version},
        {"native", !manifest.library.empty()},
        {"source", pi::fs::to_utf8(manifest.source)},
        {"library", pi::fs::to_utf8(manifest.library)},
        {"command", manifest.command},
        {"capabilities", manifest.capabilities},
        {"tools", std::move(tools)},
        {"signature", Json{{"state", to_string(check.state)},
                           {"keyId", check.key_id},
                           {"message", check.message}}},
    });
  }
  Json hook_list = Json::array();
  for (const auto& hook : hooks) {
    hook_list.push_back(Json{{"hook", hook.hook},
                             {"plugin", hook.plugin},
                             {"action", hook.action},
                             {"fields", hook.fields},
                             {"detail", hook.detail},
                             {"durationUs", hook.duration_us}});
  }
  return Json{{"plugins", std::move(plugins)},
              {"hooks", std::move(hook_list)},
              {"droppedEvents", dropped_events},
              {"trustKeys", trust.keys().size()}};
}

} // namespace pi::plugin
