#pragma once

// libcurl 的薄封装：只做"POST 一段 JSON，把响应字节实时交给回调"。
//
// 每个请求独立 easy handle，不跨线程共享；不包装 curl multi。
// 响应头到达后即可判定状态码：非 2xx 时字节只进错误缓冲，不喂给
// 解析器，避免把错误 JSON 当成事件流。

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pi::provider {

struct ChatResult;

using StreamSink = std::function<void(std::string_view bytes)>;
// 返回 false 主动结束读取（例如 SSE 已拿到匹配响应）；响应状态仍为 2xx。
using StreamSinkEx = std::function<bool(std::string_view bytes)>;

// 响应头到达（状态行 + 全部响应头）时回调；含非 2xx。
using ResponseCallback =
    std::function<void(long status,
                       const std::vector<std::pair<std::string, std::string>>& headers)>;

struct HttpResponse {
  long status = 0;
  std::string error; // libcurl 错误信息；空表示传输完成
  std::string body;  // 非 2xx 时收集的响应体（最多 64 KiB）
  // 响应头（小写名），供 MCP 等协议读取 session/content-type。
  std::vector<std::pair<std::string, std::string>> headers;
  // 服务端 Retry-After（毫秒），用于退避重试。
  std::optional<std::int64_t> retry_after_ms;
  // 是否已经向 sink 交付过 2xx 数据；已交付的请求不能安全重试。
  bool delivered = false;

  [[nodiscard]] bool ok() const noexcept { return error.empty() && status >= 200 && status < 300; }
  [[nodiscard]] std::string header(std::string_view name) const;
};

// 阻塞调用。sink 仅在 2xx 时被调用。
[[nodiscard]] HttpResponse post_json_stream(const std::string& url,
                                            const std::vector<std::string>& headers,
                                            const std::string& body, const StreamSink& sink,
                                            std::int64_t timeout_ms,
                                            const std::atomic_bool* cancel = nullptr,
                                            const ResponseCallback& on_response = {});

// 同 post_json_stream，但 sink 返回 false 时停止读取并按成功返回。
[[nodiscard]] HttpResponse post_json_stream_ex(const std::string& url,
                                               const std::vector<std::string>& headers,
                                               const std::string& body, const StreamSinkEx& sink,
                                               std::int64_t timeout_ms,
                                               const std::atomic_bool* cancel = nullptr,
                                               const ResponseCallback& on_response = {});

// GET；sink 仅在 2xx 时被调用（用于 OAuth 等需要读取响应体的场景）。
[[nodiscard]] HttpResponse get_json(const std::string& url, const std::vector<std::string>& headers,
                                    const StreamSink& sink, std::int64_t timeout_ms);

// 可读的错误描述，包含状态码与响应体摘要。
[[nodiscard]] std::string describe_http_error(const HttpResponse& response);

// 按状态码分类并抛出 ProviderError；provider 层统一使用。
[[noreturn]] void throw_http_error(const HttpResponse& response,
                                   const ChatResult* partial = nullptr);

} // namespace pi::provider
