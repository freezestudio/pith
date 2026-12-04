#include "provider/http.hpp"

#include "provider/types.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <exception>
#include <mutex>
#include <stdexcept>

namespace pi::provider {

namespace {

std::once_flag g_curl_init;

void ensure_curl() {
  std::call_once(g_curl_init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct TransferContext {
  ResponseCallback on_response;
  bool response_notified = false;
  const StreamSinkEx* sink = nullptr;
  const std::atomic_bool* cancel = nullptr;
  long status = 0;
  std::string error_body;
  std::string curl_error;
  std::vector<std::pair<std::string, std::string>> headers;
  std::optional<std::int64_t> retry_after_ms;
  bool delivered = false;
  bool aborted = false;
  bool timed_out = false;
  // sink 主动返回 false（如 SSE 已拿到匹配响应），按成功结束读取。
  bool stopped = false;
  // 流式请求没有总时长上限，用“多久没有收到任何字节”判超时。
  std::int64_t idle_timeout_ms = 0;
  std::chrono::steady_clock::time_point last_activity = std::chrono::steady_clock::now();
  // 解析器/回调抛出的异常。不能让它穿过 libcurl 的 C 栈帧，先存下来，
  // 等 curl_easy_perform 返回并清理句柄后再重抛。
  std::exception_ptr sink_error;

  static constexpr std::size_t kMaxErrorBody = 64 * 1024;
};

bool cancelled(const TransferContext& ctx) {
  return ctx.cancel != nullptr && ctx.cancel->load(std::memory_order_relaxed);
}

std::string_view trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
                           text.back() == '\n')) {
    text.remove_suffix(1);
  }
  return text;
}

std::size_t header_callback(char* buffer, std::size_t size, std::size_t nitems, void* userdata) {
  auto* ctx = static_cast<TransferContext*>(userdata);
  ctx->last_activity = std::chrono::steady_clock::now();
  const std::string_view line{buffer, size * nitems};

  // 只关心状态行，例如 "HTTP/1.1 200 OK"。
  if (line.starts_with("HTTP/")) {
    const auto first_space = line.find(' ');
    if (first_space != std::string_view::npos) {
      const auto rest = line.substr(first_space + 1);
      ctx->status = std::strtol(std::string{rest.substr(0, rest.find(' '))}.c_str(), nullptr, 10);
    }
    ctx->headers.clear();
    ctx->retry_after_ms.reset();
    ctx->response_notified = false;
    return size * nitems;
  }

  // 空行表示响应头结束：在消费响应体之前通知一次。
  if (trim(line).empty()) {
    if (!ctx->response_notified && ctx->status >= 200 && ctx->on_response) {
      ctx->response_notified = true;
      try {
        ctx->on_response(ctx->status, ctx->headers);
      } catch (...) {
        // 回调不得影响传输。
      }
    }
    return size * nitems;
  }

  const auto colon = line.find(':');
  if (colon == std::string_view::npos) {
    return size * nitems;
  }
  std::string name = std::string{trim(line.substr(0, colon))};
  std::transform(name.begin(), name.end(), name.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const std::string_view value = trim(line.substr(colon + 1));

  ctx->headers.emplace_back(name, std::string{value});

  if (name == "retry-after-ms" || name == "retry-after") {
    const std::string text{value};
    char* end = nullptr;
    const double parsed = std::strtod(text.c_str(), &end);
    if (end != text.c_str() && parsed >= 0) {
      const std::int64_t ms = name == "retry-after-ms" ? static_cast<std::int64_t>(parsed)
                                                       : static_cast<std::int64_t>(parsed * 1000.0);
      ctx->retry_after_ms = ms;
    }
  }
  return size * nitems;
}

std::size_t write_callback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
  auto* ctx = static_cast<TransferContext*>(userdata);
  ctx->last_activity = std::chrono::steady_clock::now();
  if (cancelled(*ctx)) {
    ctx->aborted = true;
    return 0;
  }

  const std::size_t total = size * nmemb;
  if (ctx->status >= 200 && ctx->status < 300) {
    ctx->delivered = true;
    bool keep_going = true;
    try {
      keep_going = (*ctx->sink)(std::string_view{ptr, total});
    } catch (...) {
      ctx->sink_error = std::current_exception();
      return 0;
    }
    if (!keep_going) {
      ctx->stopped = true;
      return 0;
    }
    return total;
  }

  // 错误响应：只保留前缀，供上层拼错误信息。
  const std::size_t room = TransferContext::kMaxErrorBody - ctx->error_body.size();
  if (room > 0) {
    ctx->error_body.append(ptr, std::min(total, room));
  }
  return total;
}

int progress_callback(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  auto* ctx = static_cast<TransferContext*>(userdata);
  if (cancelled(*ctx)) {
    ctx->aborted = true;
    return 1;
  }
  if (ctx->idle_timeout_ms > 0) {
    const auto idle = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - ctx->last_activity);
    if (idle.count() > ctx->idle_timeout_ms) {
      ctx->timed_out = true;
      return 1;
    }
  }
  return 0;
}

} // namespace

namespace {

HttpResponse perform_request(const std::string& url, const std::vector<std::string>& headers,
                             const std::string& body, const StreamSinkEx& sink,
                             std::int64_t timeout_ms, const std::atomic_bool* cancel,
                             bool is_post, const ResponseCallback& on_response) {
  ensure_curl();

  CURL* curl = curl_easy_init();
  if (curl == nullptr) {
    throw std::runtime_error("libcurl: curl_easy_init 失败");
  }

  curl_slist* header_list = nullptr;
  for (const auto& header : headers) {
    header_list = curl_slist_append(header_list, header.c_str());
  }

  TransferContext ctx;
  ctx.sink = &sink;
  ctx.cancel = cancel;
  ctx.on_response = on_response;
  ctx.idle_timeout_ms = timeout_ms > 0 ? timeout_ms : 0;

  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  if (is_post) {
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
  } else {
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
  }
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_callback);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
  if (is_post) {
    // 流式响应可能持续很久（长 thinking / 长回复），不能按总时长硬截断；
    // 卡死由 progress_callback 的 idle 检测兜底。
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 0L);
  } else {
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeout_ms));
  }
  curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "pith/0.1");
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_callback);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);

  const CURLcode code = curl_easy_perform(curl);

  HttpResponse response;
  response.status = ctx.status;
  response.headers = std::move(ctx.headers);
  response.retry_after_ms = ctx.retry_after_ms;
  response.delivered = ctx.delivered;
  if (code != CURLE_OK && !ctx.stopped) {
    response.error =
        ctx.aborted ? "aborted" : (ctx.timed_out ? "timeout" : curl_easy_strerror(code));
  }
  if (!response.ok()) {
    response.body = std::move(ctx.error_body);
  }

  curl_slist_free_all(header_list);
  curl_easy_cleanup(curl);

  if (ctx.sink_error) {
    std::rethrow_exception(ctx.sink_error);
  }
  return response;
}

} // namespace

HttpResponse post_json_stream(const std::string& url, const std::vector<std::string>& headers,
                              const std::string& body, const StreamSink& sink,
                              std::int64_t timeout_ms, const std::atomic_bool* cancel,
                              const ResponseCallback& on_response) {
  StreamSinkEx until = [&sink](std::string_view bytes) {
    sink(bytes);
    return true;
  };
  return perform_request(url, headers, body, until, timeout_ms, cancel, true, on_response);
}

HttpResponse post_json_stream_ex(const std::string& url, const std::vector<std::string>& headers,
                                 const std::string& body, const StreamSinkEx& sink,
                                 std::int64_t timeout_ms, const std::atomic_bool* cancel,
                                 const ResponseCallback& on_response) {
  return perform_request(url, headers, body, sink, timeout_ms, cancel, true, on_response);
}

HttpResponse get_json(const std::string& url, const std::vector<std::string>& headers,
                      const StreamSink& sink, std::int64_t timeout_ms) {
  StreamSinkEx until = [&sink](std::string_view bytes) {
    sink(bytes);
    return true;
  };
  return perform_request(url, headers, {}, until, timeout_ms, nullptr, false, {});
}

void throw_http_error(const HttpResponse& response, const ChatResult* partial) {
  ErrorKind kind = ErrorKind::Unknown;
  if (response.error == "aborted") {
    kind = ErrorKind::Aborted;
  } else if (response.status == 0) {
    kind = ErrorKind::Network;
  } else if (response.status == 401 || response.status == 403) {
    kind = ErrorKind::Auth;
  } else if (response.status == 408 || response.status == 409 || response.status == 429) {
    kind = ErrorKind::RateLimit;
  } else if (response.status == 529) {
    kind = ErrorKind::Overloaded;
  } else if (response.status >= 500) {
    kind = ErrorKind::ServerError;
  } else if (response.status >= 400) {
    kind = ErrorKind::BadRequest;
  }
  ProviderError error{kind, describe_http_error(response), response.status,
                      response.retry_after_ms};
  if (kind == ErrorKind::Aborted && partial != nullptr) {
    error.partial = *partial;
  }
  throw error;
}

std::string HttpResponse::header(std::string_view name) const {
  std::string lower{name};
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  for (const auto& [key, value] : headers) {
    if (key == lower) {
      return value;
    }
  }
  return {};
}

std::string describe_http_error(const HttpResponse& response) {
  std::string out = "HTTP 请求失败";
  if (!response.error.empty()) {
    out += "（" + response.error + "）";
  }
  if (response.status != 0) {
    out += "，状态码 " + std::to_string(response.status);
  }
  if (!response.body.empty()) {
    out += "，响应: " + response.body.substr(0, 2048);
  }
  return out;
}

} // namespace pi::provider
