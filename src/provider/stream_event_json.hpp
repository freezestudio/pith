#pragma once

// provider 流事件的 JSON 视图（插件 provider_stream_event）。
//
// 注意：pith 暴露的是已解析/归一化的 StreamEvent，不是原始 SSE 帧；
// 上游 provider 的 raw chunk 不在插件层可见。

#include "provider/types.hpp"

namespace pi::provider {

[[nodiscard]] Json stream_event_to_json(const ProviderStreamInfo& info, const StreamEvent& event);

} // namespace pi::provider
