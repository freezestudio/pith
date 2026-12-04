#pragma once

// 模型注册表：内置默认值 + <agent-dir>/models.json 与 <project-dir>/models.json。
//
// models.json 只实现核心字段：providers.<id>.{baseUrl,api,apiKey,models[]}，
// 每个 model 支持 id/name/api/baseUrl/reasoning/contextWindow/maxTokens/input/cost。

#include "provider/types.hpp"

#include "base/image_resize.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pi::provider {

// models.json 的 compat 子集：只承载会影响请求形状的字段。
struct ModelCompat {
  bool supports_reasoning_effort = true;
  std::string max_tokens_field = "max_tokens";
  bool requires_reasoning_content = false;
  // openai / deepseek / openrouter / zai / qwen / together / ant-ling；
  // 空表示沿用历史行为。
  std::string thinking_format;
  // OpenAI Chat Completions：是否发送 store=false。
  bool supports_store = false;
  // OpenAI Chat Completions：system prompt 使用 developer 角色。
  bool supports_developer_role = false;
  // OpenAI Chat Completions：stream_options.include_usage。
  bool supports_usage_in_streaming = true;
  // OpenAI Chat Completions / Responses：工具 JSON schema 带 strict 字段。
  bool supports_strict_mode = false;
  // Anthropic：是否允许 temperature（自适应 thinking / Opus 4.7+ 不支持）。
  bool supports_temperature = true;
  // Anthropic：thinking 使用 adaptive 而不是 budget。
  bool force_adaptive_thinking = false;
  // Anthropic message threads：服务端保存会话，后续请求只发送新增消息。
  bool supports_message_threads = false;
  // Bedrock Kimi K3/GLM 5.3：用 additionalModelRequestFields.reasoning_effort 控制思考级别。
  bool bedrock_reasoning_effort = false;
  // 会话亲和：把同一会话路由到同一后端，提升 prompt cache 命中。
  bool send_session_affinity_headers = false;
  // openai / openai-nosession / openrouter；默认 openai。
  std::string session_affinity_format = "openai";
  // OpenAI prompt cache：auto / enabled / disabled。
  std::string prompt_cache_key_mode = "auto";
  // 是否支持 prompt_cache_retention / cache_control ttl 长缓存。
  bool supports_long_cache_retention = true;
};

struct ModelInfo {
  std::string id;
  std::string name;
  std::string provider;
  // openai-completions / anthropic-messages
  std::string api = "openai-completions";
  std::string base_url;
  std::string api_key{};
  std::string region{};
  bool reasoning = false;
  bool image_input = false;
  std::int64_t context_window = 128'000;
  std::int64_t max_tokens = 16'384;
  double cost_input = 0.0;
  double cost_output = 0.0;
  double cost_cache_read = 0.0;
  double cost_cache_write = 0.0;
  std::vector<CostTier> cost_tiers;
  // promptCache：缓存条目存活时间（秒）。0 表示该档位不可用。
  std::int64_t prompt_cache_short = 0;
  std::int64_t prompt_cache_long = 0;
  // thinkingLevelMap：用户级别 -> provider effort；nullopt 表示该级别不支持。
  std::unordered_map<std::string, std::optional<std::string>> thinking_level_map;
  ModelCompat compat;
  // OpenAI 兼容请求体的自由参数；按级别覆盖。
  Json sampling_params = Json::object();
  Json sampling_params_by_thinking_level = Json::object();
  // inputLimits.maxRequestBytes；0 表示不限制。
  std::int64_t max_request_bytes = 0;
  // inputLimits.images.resize；未配置时 active() 为 false。
  base::ImageResizeLimits image_resize;
  // 额外请求头（"Name: value"），provider 与 model 级合并。
  std::vector<std::string> headers;
  // authHeader：用 Authorization: Bearer 发送 API key（Anthropic 等）。
  bool bearer_auth = false;
};

struct ThinkingSelection {
  bool thinking = false;
  // 实际生效的级别（不支持时为 off）。
  std::string level = "off";
  // 传给 provider 的 effort。
  std::string effort;
};

// 按模型 thinkingLevelMap 把用户级别解析为 thinking + effort。
[[nodiscard]] ThinkingSelection resolve_thinking(const ModelInfo& model,
                                                 std::string_view requested_level,
                                                 bool enabled);

struct ModelResolveResult {
  const ModelInfo* model = nullptr;
  // --model 的 :thinking 后缀。
  std::string thinking_level;
  // 虚拟模型声明的 fallback 链。
  std::vector<const ModelInfo*> fallbacks;
};

// models.json 加载期诊断。供 CLI/TUI 的 stderr 与 RPC 的 /diagnostics 共用；
// message 不含文件路径，path 单独给出，便于结构化消费者。
struct ModelDiagnostic {
  std::string severity = "warning";
  std::string source = "models.json";
  std::string path;
  std::string message;
};

[[nodiscard]] Json model_diagnostic_json(const ModelDiagnostic& diagnostic);
// "path: message"（path 为空时只返回 message）。
[[nodiscard]] std::string format_model_diagnostic(const ModelDiagnostic& diagnostic);

struct VirtualModel {
  std::string model;
  std::string thinking;
  std::vector<std::string> fallbacks;
};

class ModelRegistry {
public:
  // 内置模型 + agent dir / project 的 models.json。
  [[nodiscard]] static ModelRegistry load(const std::filesystem::path& agent_dir,
                                          const std::filesystem::path& project_dir,
                                          std::vector<ModelDiagnostic>& diagnostics,
                                          bool load_project = true);
  // 兼容包装：把诊断压平成 "path: message" 字符串。
  [[nodiscard]] static ModelRegistry load(const std::filesystem::path& agent_dir,
                                          const std::filesystem::path& project_dir,
                                          std::vector<std::string>& warnings,
                                          bool load_project = true);

  [[nodiscard]] const std::vector<ModelInfo>& all() const noexcept { return models_; }
  [[nodiscard]] const std::unordered_map<std::string, VirtualModel>& virtual_models() const noexcept {
    return virtual_models_;
  }

  // pattern：精确 ID、provider/id、或大小写不敏感的 id/name 子串；可带 :thinking。
  [[nodiscard]] ModelResolveResult resolve(const std::string& pattern,
                                           const std::string& provider_filter) const;

  [[nodiscard]] std::vector<const ModelInfo*> search(const std::string& query) const;

  // 按逗号列表模式匹配模型，用于 --models / Ctrl+P 循环。
  // 支持 provider/id、通配符（* ?）与大小写不敏感子串；忽略 :thinking 后缀。
  [[nodiscard]] std::vector<const ModelInfo*>
  match_patterns(const std::vector<std::string>& patterns) const;

private:
  [[nodiscard]] const ModelInfo* find(std::string_view provider, std::string_view id) const;
  [[nodiscard]] ModelResolveResult resolve_impl(const std::string& pattern,
                                                const std::string& provider_filter,
                                                int depth) const;

  std::vector<ModelInfo> models_;
  std::unordered_map<std::string, VirtualModel> virtual_models_;
};

// provider 默认的 API key 环境变量名；未知 provider 返回空串。
[[nodiscard]] std::string provider_env_key(std::string_view provider);

// 展开字符串中的 {ENV_NAME} 占位符；缺少环境变量时返回 false。
// 用于 Cloudflare 等把账号信息写进 baseUrl 的 provider。
[[nodiscard]] bool expand_env_placeholders(std::string& value);

[[nodiscard]] std::string format_token_count(std::int64_t tokens);

} // namespace pi::provider
