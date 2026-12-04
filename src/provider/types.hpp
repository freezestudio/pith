#pragma once

// provider 公共类型。
//
// 只描述"与模型的一次对话"，不绑定具体协议。OpenAI 兼容与 Anthropic
// Messages 两种实现各自负责请求编码与流式解码，最终都产出 ChatResult，
// 并可直接转成 pi 会话格式的 assistant message。

#include "base/json.hpp"
#include "base/tool_spec.hpp"
#include "provider/http.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace pi::provider {

using Json = ::pi::Json;
using ToolSpec = ::pi::ToolSpec;

// prompt cache 保留档位。None 表示不发送缓存控制；Long 使用 provider 的 1h TTL。
enum class CacheRetention { None, Short, Long };

// 模型单价，单位：USD / 百万 token。来自 models.json，与 pi 的 ModelCost 对齐。
// 阶梯价：按请求总输入 token 选择最高匹配档，整单按该档单价计费。
struct CostTier {
  std::int64_t input_tokens_above = 0;
  double input = 0.0;
  double output = 0.0;
  double cache_read = 0.0;
  double cache_write = 0.0;
};

struct CostRates {
  double input = 0.0;
  double output = 0.0;
  double cache_read = 0.0;
  double cache_write = 0.0;
  std::vector<CostTier> tiers;

  [[nodiscard]] bool any() const noexcept {
    return input != 0.0 || output != 0.0 || cache_read != 0.0 || cache_write != 0.0 ||
           !tiers.empty();
  }
};

struct Usage {
  std::int64_t input_tokens = 0;
  std::int64_t output_tokens = 0;
  std::int64_t cache_read_tokens = 0;
  std::int64_t cache_write_tokens = 0;
  // cacheWrite 中按 1h TTL 写入的部分（Anthropic 按 2× input 计价）。
  std::int64_t cache_write_1h_tokens = 0;
  std::int64_t reasoning_tokens = 0;
  std::int64_t total_tokens = 0;
  // 目录价估算（USD）；cost 为四项之和。
  double cost_input = 0.0;
  double cost_output = 0.0;
  double cost_cache_read = 0.0;
  double cost_cache_write = 0.0;
  double cost = 0.0;
};

struct ChatRequest;
struct Config;

// Anthropic message threads 的会话级状态：记录上一次完整请求的前缀与回复 id。
struct ThreadState {
  std::mutex mutex;
  std::string key;
  std::size_t prefix_count = 0;
  std::string prefix_hash;
  std::string reply_id;
  bool disabled = false;

  void reset() {
    key.clear();
    prefix_count = 0;
    prefix_hash.clear();
    reply_id.clear();
    disabled = false;
  }
};

// 按单价写回 usage.cost_* 与 usage.cost；无单价时全部为 0。
void apply_cost(Usage& usage, const CostRates& rates);

// 合并 models.json 的 samplingParams / samplingParamsByThinkingLevel。
void apply_sampling_params(Json& body, const Config& config, const ChatRequest& request);

// 会话亲和请求头的格式（三种 API 的头集合不同）。
enum class SessionAffinityStyle { OpenAiChat, OpenAiResponses, Anthropic };

// 按 pi 语义追加会话亲和头；session_id 为空时不追加。
void append_session_affinity_headers(std::vector<std::string>& headers,
                                     const std::string& session_id, bool send,
                                     const std::string& format, SessionAffinityStyle style);

// OpenAI prompt_cache_key 最多 64 个码点；按 UTF-8 边界截断。
[[nodiscard]] std::string clamp_prompt_cache_key(std::string_view key,
                                                 std::size_t max_codepoints = 64);

// inputLimits.maxRequestBytes 超限时抛 ProviderError(BadRequest)。
void enforce_request_limit(const Json& body, const Config& config);

// pi 会话格式的 usage 对象（token + cost 明细）。
[[nodiscard]] Json usage_to_json(const Usage& usage);

struct ToolCall {
  int index = 0;
  std::string id;
  std::string name;
  // 模型返回的原始 JSON 文本（流式增量拼接后的结果）。
  std::string arguments;
  // Gemini / Vertex 的 thought signature，回放工具调用时必须原样带回。
  std::string thought_signature;

  // 解析失败时返回 {"__raw": "..."}，交由工具层报错，不在这里抛异常。
  [[nodiscard]] Json parsed_arguments() const;
};

struct StreamEvent {
  enum class Kind { TextDelta, ThinkingDelta, ToolCallDelta, Stop, Error };

  Kind kind = Kind::TextDelta;
  std::string text; // TextDelta / ThinkingDelta / Error
  int tool_index = 0;
  std::string tool_id;
  std::string tool_name;
  std::string arguments_delta; // 本次增量，不是累计值
  std::string stop_reason;     // 已映射为 pi 风格（toolUse/stop/...）
  Usage usage;
};

using EventCallback = std::function<void(const StreamEvent&)>;

struct ChatRequest {
  // 元数据：不参与协议编码，仅供事件钩子/日志识别当前模型。
  std::string provider;
  std::string model;
  // 当前会话 id；Anthropic threads 用它绑定服务端会话。
  std::string session_id;
  std::string system;
  // pi 会话里的 message 对象（role/content/toolCallId/...）。
  std::vector<Json> messages;
  std::vector<ToolSpec> tools;

  bool thinking = true;
  // 当前模型是否支持 reasoning；用于 Gemini thinkingConfig 等协议分支。
  bool reasoning_model = false;
  // low / high / max；空串表示不发送。
  std::string effort = "high";
  // 用户选择的原始级别（off/minimal/.../max），用于 samplingParamsByThinkingLevel。
  std::string thinking_level = "high";
  // 0 表示使用服务端默认值。
  std::int64_t max_tokens = 0;
  // 每个请求追加的头（插件 before_provider_headers）。
  std::vector<std::string> extra_headers;
  std::optional<double> temperature;
  // Anthropic 等支持显式 prompt cache 的 provider 使用；其他 provider 忽略。
  CacheRetention cache_retention = CacheRetention::None;
};

struct ChatResult {
  std::string text;
  std::string thinking;
  std::string thinking_signature;
  // Gemini 文本块的 thoughtSignature（非 thinking 内容）。
  std::string text_signature;
  std::vector<ToolCall> tool_calls;
  Usage usage;
  std::string stop_reason;
  std::string response_id;
  std::string model;
  std::string provider;
  std::string api; // openai-completions / anthropic-messages

  [[nodiscard]] bool has_tool_calls() const noexcept { return !tool_calls.empty(); }

  // 生成 pi 会话格式的 assistant message。
  [[nodiscard]] Json to_session_message(std::int64_t timestamp_ms) const;
};

struct Config {
  std::string base_url{"https://api.deepseek.com"};
  std::string api_key;
  std::string model{"deepseek-flash"};
  std::string provider{"deepseek"};
  std::int64_t timeout_ms{180000};
  // 可重试错误（408/409/429/5xx/网络）的最大重试次数。
  int max_retries{3};
  std::int64_t max_retry_delay_ms{60'000};
  // Azure OpenAI v1 API 版本（默认 v1）。
  std::string api_version{"v1"};
  // 额外请求头（"Name: value"），用于 Copilot 等要求特定标识的 provider。
  std::vector<std::string> headers;
  // Anthropic Messages：用 Authorization: Bearer 代替 x-api-key（OAuth）。
  bool bearer_auth = false;
  // Anthropic OAuth（Claude Pro/Max）：追加 Claude Code 身份 system 块与 beta 头。
  bool oauth_identity = false;
  // models.json compat 子集（主要影响 OpenAI Chat Completions）。
  bool supports_reasoning_effort = true;
  std::string max_tokens_field = "max_tokens";
  bool requires_reasoning_content = false;
  // openai / deepseek / openrouter / zai / qwen / together / ant-ling；
  // 空表示沿用历史行为。
  std::string thinking_format;
  bool supports_store = false;
  bool supports_developer_role = false;
  bool supports_usage_in_streaming = true;
  bool supports_strict_mode = false;
  bool supports_temperature = true;
  bool force_adaptive_thinking = false;
  // Anthropic message threads；仅当 endpoint 支持时由 runtime 打开。
  bool supports_message_threads = false;
  // Bedrock Kimi K3/GLM 5.3：additionalModelRequestFields.reasoning_effort。
  bool bedrock_reasoning_effort = false;
  std::shared_ptr<ThreadState> threads;
  // 会话亲和：把同一会话路由到同一后端，提升 prompt cache 命中。
  std::string session_id;
  bool send_session_affinity_headers = false;
  // openai / openai-nosession / openrouter；默认 openai。
  std::string session_affinity_format = "openai";
  // OpenAI prompt cache：auto / enabled / disabled。
  std::string prompt_cache_key_mode = "auto";
  bool supports_long_cache_retention = true;
  // 自由 sampling 参数；按 OpenAI 兼容请求体字段合并（后者覆盖前者）。
  Json sampling_params = Json::object();
  Json sampling_params_by_thinking_level = Json::object();
  // 请求体上限；0 表示不限制。
  std::int64_t max_request_bytes = 0;
  // 响应头到达时回调（含非 2xx）；插件 after_provider_response 使用。
  ResponseCallback on_response;
  // AWS Bedrock
  std::string region;
  std::string aws_access_key;
  std::string aws_secret_key;
  std::string aws_session_token;
};

enum class Api {
  OpenAiCompletions,
  AnthropicMessages,
  OpenAiResponses,
  GoogleGenerativeAi,
  AzureOpenAiCompletions,
  AzureOpenAiResponses,
  AwsBedrock
};

// Api 的稳定字符串名（与 models.json 的 api 字段一致）。
[[nodiscard]] std::string_view api_name(Api api) noexcept;

// provider 失败的分类；用于重试/fallback 决策与诊断。
enum class ErrorKind {
  Unknown,
  Aborted,
  Auth,
  BadRequest,
  RateLimit,
  ServerError,
  Network,
  Overloaded,
};

[[nodiscard]] std::string_view error_kind_name(ErrorKind kind) noexcept;

struct ProviderError : std::runtime_error {
  ErrorKind kind = ErrorKind::Unknown;
  long status = 0;
  std::optional<std::int64_t> retry_after_ms;
  // HTTP 错误通常发生在 provider 已按 max_retries 重试之后；流解析错误为 false。
  bool after_retries = true;
  // 中止时已收到的部分结果（文本/thinking/工具调用），供 agent 落盘。
  std::optional<ChatResult> partial;

  ProviderError(ErrorKind error_kind, std::string message, long http_status = 0,
                std::optional<std::int64_t> retry_after = std::nullopt,
                bool retried = true)
      : std::runtime_error(std::move(message)),
        kind(error_kind),
        status(http_status),
        retry_after_ms(retry_after),
        after_retries(retried) {}
};

// 流事件的上下文元数据（插件 provider_stream_event 使用）。
struct ProviderStreamInfo {
  std::string provider;
  std::string model;
  std::string api;
};

class Provider {
public:
  virtual ~Provider() = default;

  // 配置代次：RelayProvider 在切换模型/链时递增，用于让缓存预热等
  // 后台任务识别“请求已过期”。
  [[nodiscard]] virtual std::uint64_t generation() const noexcept { return 0; }
  virtual ChatResult chat(const ChatRequest& request, const EventCallback& on_event = {},
                          const std::atomic_bool* cancel = nullptr) = 0;
  [[nodiscard]] virtual Api api() const noexcept = 0;
};

[[nodiscard]] std::unique_ptr<Provider> make_openai_provider(Config config);
[[nodiscard]] std::unique_ptr<Provider> make_google_provider(Config config);
[[nodiscard]] std::unique_ptr<Provider> make_responses_provider(Config config);
[[nodiscard]] std::unique_ptr<Provider> make_azure_completions_provider(Config config);
[[nodiscard]] std::unique_ptr<Provider> make_azure_responses_provider(Config config);
[[nodiscard]] std::unique_ptr<Provider> make_bedrock_provider(Config config);
[[nodiscard]] std::unique_ptr<Provider> make_anthropic_provider(Config config);
[[nodiscard]] std::unique_ptr<Provider> make_provider(Api api, Config config);

// 原始 stop reason → pi 的 stopReason。
[[nodiscard]] std::string map_stop_reason(Api api, std::string_view raw);

} // namespace pi::provider
