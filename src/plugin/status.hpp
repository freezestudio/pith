#pragma once

// 插件状态快照（RPC / 诊断共用）。
//
// 包含清单、签名状态、最近钩子记录与流事件丢弃计数。

#include "base/json.hpp"
#include "plugin/host.hpp"
#include "plugin/manifest.hpp"
#include "plugin/signature.hpp"

#include <cstdint>
#include <vector>

namespace pi::plugin {

// 单条钩子记录的 JSON 视图（RPC 实时通知）。
[[nodiscard]] Json hook_record_json(const PluginHookRecord& record);

[[nodiscard]] Json plugin_status_json(const PluginDiscovery& discovery, const TrustStore& trust,
                                      const std::vector<PluginHookRecord>& hooks,
                                      std::uint64_t dropped_events);

} // namespace pi::plugin
