#include "provider/models.hpp"
#include "base/fs.hpp"
#include "platform/process.hpp"

#include "models_builtin.hpp"

#include "provider/types.hpp"
#include "base/glob.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string_view>
#include <unordered_map>

namespace pi::provider {

namespace {

using Json = provider::Json;

std::string lowercase(std::string_view text) {
  std::string out{text};
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool is_supported_api(const std::string& api) {
  return api == "openai-completions" || api == "anthropic-messages" || api == "openai-responses" ||
         api == "google-generative-ai" || api == "azure-openai-completions" ||
         api == "azure-openai-responses" || api == "bedrock-converse-stream";
}

// baseUrl 里的 {ENV_NAME} 占位符（Cloudflare 等）。
bool expand_env_placeholders_impl(std::string& value) {
  std::size_t start = 0;
  while ((start = value.find('{', start)) != std::string::npos) {
    const std::size_t end = value.find('}', start + 1);
    if (end == std::string::npos) {
      break;
    }
    const std::string name = value.substr(start + 1, end - start - 1);
    const auto env = name.empty() ? std::nullopt : platform::get_env(name);
    if (!env.has_value() || env->empty()) {
      return false;
    }
    value.replace(start, end - start + 1, *env);
    start += env->size();
  }
  return true;
}

std::string resolve_secret(std::string value) {
  if (value.starts_with("$$")) {
    return "$" + value.substr(2);
  }
  if (value.starts_with("$!")) {
    return "!" + value.substr(2);
  }
  if (value.starts_with("!")) {
    // 凭证代理：命令由用户自己的 models.json 提供，等同本地配置的信任级别。
    const std::string command = value.substr(1);
    if (command.empty()) {
      return {};
    }
    const auto captured = platform::capture_command(command);
    if (!captured) {
      return {};
    }
    std::string output = *captured;
    while (!output.empty() && (output.back() == '\n' || output.back() == '\r')) {
      output.pop_back();
    }
    return output;
  }
  if (value.starts_with("${") && value.ends_with("}")) {
    const std::string name = value.substr(2, value.size() - 3);
    return platform::get_env(name).value_or(std::string{});
  }
  if (value.starts_with("$") && value.size() > 1) {
    return platform::get_env(std::string_view{value}.substr(1)).value_or(std::string{});
  }
  return value;
}

std::int64_t number_or(const Json& object, const char* key, std::int64_t fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_number() ? it->get<std::int64_t>() : fallback;
}

double double_or(const Json& object, const char* key, double fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_number() ? it->get<double>() : fallback;
}

bool bool_or(const Json& object, const char* key, bool fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

std::string string_or(const Json& object, const char* key, std::string fallback = {}) {
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>() : std::move(fallback);
}

std::vector<std::string> parse_headers(const Json& value) {
  std::vector<std::string> headers;
  if (!value.is_object()) {
    return headers;
  }
  for (const auto& [name, item] : value.items()) {
    if (item.is_string()) {
      headers.push_back(name + ": " + resolve_secret(item.get<std::string>()));
    }
  }
  return headers;
}

std::vector<std::string> merge_headers(std::vector<std::string> base,
                                       const std::vector<std::string>& extra) {
  for (const auto& header : extra) {
    const std::string name = header.substr(0, header.find(':'));
    bool replaced = false;
    for (auto& existing : base) {
      if (existing.substr(0, existing.find(':')) == name) {
        existing = header;
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      base.push_back(header);
    }
  }
  return base;
}

std::string normalize_effort(std::string_view level) {
  if (level == "minimal" || level == "low") {
    return "low";
  }
  if (level == "xhigh" || level == "max") {
    return "max";
  }
  return std::string{level};
}

struct ProviderDefaults {
  std::string base_url;
  std::string api;
  std::string env_key;
};

const std::unordered_map<std::string, ProviderDefaults>& provider_defaults() {
  static const std::unordered_map<std::string, ProviderDefaults> defaults = {
      {"deepseek", {"https://api.deepseek.com", "openai-completions", "DEEPSEEK_API_KEY"}},
      {"anthropic", {"https://api.anthropic.com", "anthropic-messages", "ANTHROPIC_API_KEY"}},
      {"openai", {"https://api.openai.com/v1", "openai-completions", "OPENAI_API_KEY"}},
      {"google",
       {"https://generativelanguage.googleapis.com", "google-generative-ai", "GEMINI_API_KEY"}},
      {"azure", {"", "azure-openai-responses", "AZURE_OPENAI_API_KEY"}},
      {"amazon-bedrock", {"", "bedrock-converse-stream", "AWS_ACCESS_KEY_ID"}},
      {"github-copilot",
       {"https://api.individual.githubcopilot.com", "openai-completions", "COPILOT_GITHUB_TOKEN"}},
      {"openrouter",
       {"https://openrouter.ai/api/v1", "openai-completions", "OPENROUTER_API_KEY"}},
      {"groq", {"https://api.groq.com/openai/v1", "openai-completions", "GROQ_API_KEY"}},
      {"mistral", {"https://api.mistral.ai/v1", "openai-completions", "MISTRAL_API_KEY"}},
      {"xai", {"https://api.x.ai/v1", "openai-completions", "XAI_API_KEY"}},
      {"together", {"https://api.together.xyz/v1", "openai-completions", "TOGETHER_API_KEY"}},
      {"fireworks",
       {"https://api.fireworks.ai/inference/v1", "openai-completions", "FIREWORKS_API_KEY"}},
      {"cerebras", {"https://api.cerebras.ai/v1", "openai-completions", "CEREBRAS_API_KEY"}},
      {"ollama", {"http://localhost:11434/v1", "openai-completions", "OLLAMA_API_KEY"}},
      {"lmstudio", {"http://localhost:1234/v1", "openai-completions", "LMSTUDIO_API_KEY"}},
      {"ant-ling", {"https://api.ant-ling.com/v1", "openai-completions", "ANT_LING_API_KEY"}},
      {"baseten", {"https://inference.baseten.co/v1", "openai-completions", "BASETEN_API_KEY"}},
      {"cloudflare-ai-gateway",
       {"https://gateway.ai.cloudflare.com/v1/{CLOUDFLARE_ACCOUNT_ID}/{CLOUDFLARE_GATEWAY_ID}/"
        "compat",
        "openai-completions", "CLOUDFLARE_API_KEY"}},
      {"cloudflare-workers-ai",
       {"https://api.cloudflare.com/client/v4/accounts/{CLOUDFLARE_ACCOUNT_ID}/ai/v1",
        "openai-completions", "CLOUDFLARE_API_KEY"}},
      {"google-vertex",
       {"https://aiplatform.googleapis.com", "google-generative-ai", "GOOGLE_CLOUD_API_KEY"}},
      {"huggingface",
       {"https://router.huggingface.co/v1", "openai-completions", "HF_TOKEN"}},
      {"kimi-coding", {"https://api.kimi.com/coding/v1", "openai-completions", "KIMI_API_KEY"}},
      {"meta", {"https://api.meta.ai/v1", "openai-responses", "META_API_KEY"}},
      {"minimax", {"https://api.minimax.io/anthropic", "anthropic-messages", "MINIMAX_API_KEY"}},
      {"minimax-cn",
       {"https://api.minimaxi.com/anthropic", "anthropic-messages", "MINIMAX_CN_API_KEY"}},
      {"moonshotai", {"https://api.moonshot.ai/v1", "openai-completions", "MOONSHOT_API_KEY"}},
      {"moonshotai-cn", {"https://api.moonshot.cn/v1", "openai-completions", "MOONSHOT_API_KEY"}},
      {"nvidia", {"https://integrate.api.nvidia.com/v1", "openai-completions", "NVIDIA_API_KEY"}},
      {"opencode",
       {"https://opencode.ai/inference/openai/v1", "openai-responses", "OPENCODE_API_KEY"}},
      {"opencode-go",
       {"https://opencode.ai/inference/go/openai/v1", "openai-completions", "OPENCODE_API_KEY"}},
      {"qwen-token-plan",
       {"https://token-plan.maas.qwencloudapi.com/compatible-mode/v1", "openai-completions",
        "QWEN_TOKEN_PLAN_TEAM_API_KEY"}},
      {"qwen-token-plan-cn",
       {"https://token-plan.maas.qianwenaiapi.com/compatible-mode/v1", "openai-completions",
        "QWEN_TOKEN_PLAN_TEAM_CN_API_KEY"}},
      {"qwen-token-plan-individual",
       {"https://token-plan.maas.qwencloudapi.com/compatible-mode/v1", "openai-completions",
        "QWEN_TOKEN_PLAN_INDIVIDUAL_API_KEY"}},
      {"qwen-token-plan-individual-cn",
       {"https://token-plan.maas.qianwenaiapi.com/compatible-mode/v1", "openai-completions",
        "QWEN_TOKEN_PLAN_INDIVIDUAL_CN_API_KEY"}},
      {"vercel-ai-gateway",
       {"https://ai-gateway.vercel.sh", "openai-completions", "AI_GATEWAY_API_KEY"}},
      {"xiaomi", {"https://api.xiaomimimo.com/v1", "openai-completions", "XIAOMI_API_KEY"}},
      {"xiaomi-token-plan-ams",
       {"https://token-plan-ams.xiaomimimo.com/v1", "openai-completions",
        "XIAOMI_TOKEN_PLAN_AMS_API_KEY"}},
      {"xiaomi-token-plan-cn",
       {"https://token-plan-cn.xiaomimimo.com/v1", "openai-completions",
        "XIAOMI_TOKEN_PLAN_CN_API_KEY"}},
      {"xiaomi-token-plan-sgp",
       {"https://token-plan-sgp.xiaomimimo.com/v1", "openai-completions",
        "XIAOMI_TOKEN_PLAN_SGP_API_KEY"}},
      {"zai",
       {"https://api.z.ai/api/coding/paas/v4", "openai-completions", "ZAI_API_KEY"}},
      {"zai-coding-cn",
       {"https://open.bigmodel.cn/api/coding/paas/v4", "openai-completions",
        "ZAI_CODING_CN_API_KEY"}},
  };
  return defaults;
}

bool is_openrouter_endpoint(const std::string& provider, const std::string& base_url) {
  return provider == "openrouter" || lowercase(base_url).find("openrouter.ai") != std::string::npos;
}

// 与 pi 的 openai-completions detectCompat 对齐：按 provider/baseUrl 推断默认值，
// models.json 的 compat 再逐字段覆盖。
ModelCompat detect_openai_compat(const std::string& provider, const std::string& base_url,
                                 bool reasoning) {
  const std::string base = lowercase(base_url);
  const auto has = [&base](std::string_view needle) {
    return base.find(needle) != std::string::npos;
  };
  const bool is_zai = provider == "zai" || provider == "zai-coding-cn" || has("api.z.ai") ||
                      has("open.bigmodel.cn");
  const bool is_together = provider == "together" || has("api.together.ai") ||
                           has("api.together.xyz");
  const bool is_moonshot = provider == "moonshotai" || provider == "moonshotai-cn" ||
                           has("api.moonshot.");
  const bool is_openrouter = provider == "openrouter" || has("openrouter.ai");
  const bool is_cloudflare_workers = provider == "cloudflare-workers-ai" ||
                                     has("api.cloudflare.com");
  const bool is_cloudflare_gateway = provider == "cloudflare-ai-gateway" ||
                                     has("gateway.ai.cloudflare.com");
  const bool is_nvidia = provider == "nvidia" || has("integrate.api.nvidia.com");
  const bool is_ant_ling = provider == "ant-ling" || has("api.ant-ling.com");
  const bool is_cerebras = provider == "cerebras" || has("cerebras.ai");
  const bool is_deepseek = provider == "deepseek" || has("deepseek.com");
  const bool is_grok = provider == "xai" || has("api.x.ai");
  const bool is_openai = provider == "openai" || has("api.openai.com");
  const bool is_non_standard =
      is_nvidia || is_cerebras || is_grok || is_together || has("chutes.ai") || is_deepseek ||
      is_zai || is_moonshot || provider == "opencode" || has("opencode.ai") ||
      is_cloudflare_workers || is_cloudflare_gateway || is_ant_ling;
  const bool use_max_tokens = has("chutes.ai") || is_deepseek || is_moonshot ||
                              is_cloudflare_gateway || is_together || is_nvidia || is_ant_ling ||
                              is_zai;

  ModelCompat compat;
  compat.supports_store = !is_non_standard;
  compat.supports_developer_role = is_openai && reasoning;
  compat.supports_reasoning_effort =
      !(is_grok || is_zai || is_moonshot || is_together || is_cloudflare_gateway || is_nvidia ||
        is_ant_ling);
  compat.supports_usage_in_streaming = true;
  compat.max_tokens_field = use_max_tokens ? "max_tokens" : "max_completion_tokens";
  compat.requires_reasoning_content = is_deepseek;
  compat.thinking_format = is_deepseek   ? "deepseek"
                           : is_zai      ? "zai"
                           : is_together ? "together"
                           : is_ant_ling ? "ant-ling"
                           : is_openrouter ? "openrouter"
                                           : "openai";
  // 与 pi 一致：只有 OpenRouter 默认发送会话亲和头，格式为 openrouter；
  // 其他端点默认格式 openai，但需要 models.json 显式开启才发送。
  compat.send_session_affinity_headers = is_openrouter;
  compat.session_affinity_format = is_openrouter ? "openrouter" : "openai";
  compat.supports_long_cache_retention =
      !(is_together || is_cloudflare_workers || is_cloudflare_gateway || is_nvidia || is_ant_ling);
  return compat;
}

// Responses / Anthropic 的默认会话亲和格式；发送开关默认只对 OpenRouter 开启。
void detect_session_affinity(ModelCompat& compat, const std::string& provider,
                             const std::string& base_url, const std::string& api) {
  const bool openrouter = is_openrouter_endpoint(provider, base_url);
  compat.session_affinity_format = openrouter ? "openrouter" : "openai";
  if (api == "anthropic-messages") {
    compat.send_session_affinity_headers = openrouter;
  }
}

// Gemini 3+ 支持 VALIDATED 函数调用模式；模型 ID 可能带厂商前缀
// （如 vendor-gemini-4-argon），因此按 "gemini-<major>" 子串识别。
bool gemini_supports_strict(std::string_view model_id) {
  constexpr std::string_view marker = "gemini-";
  std::size_t found = model_id.find(marker);
  while (found != std::string_view::npos) {
    std::size_t pos = found + marker.size();
    int major = 0;
    bool has_digits = false;
    while (pos < model_id.size() && std::isdigit(static_cast<unsigned char>(model_id[pos])) != 0) {
      major = major * 10 + (model_id[pos] - '0');
      has_digits = true;
      ++pos;
    }
    if (has_digits) {
      return major >= 3;
    }
    found = model_id.find(marker, pos);
  }
  return false;
}

void apply_compat_json(ModelCompat& compat, const Json& value) {
  if (!value.is_object()) {
    return;
  }
  compat.supports_reasoning_effort =
      value.value("supportsReasoningEffort", compat.supports_reasoning_effort);
  compat.max_tokens_field = string_or(value, "maxTokensField", compat.max_tokens_field);
  compat.requires_reasoning_content = value.value(
      "requiresReasoningContentOnAssistantMessages", compat.requires_reasoning_content);
  compat.thinking_format = string_or(value, "thinkingFormat", compat.thinking_format);
  compat.supports_store = value.value("supportsStore", compat.supports_store);
  compat.supports_developer_role =
      value.value("supportsDeveloperRole", compat.supports_developer_role);
  compat.supports_usage_in_streaming =
      value.value("supportsUsageInStreaming", compat.supports_usage_in_streaming);
  compat.supports_strict_mode =
      value.value("supportsStrictMode", compat.supports_strict_mode);
  compat.supports_temperature =
      value.value("supportsTemperature", compat.supports_temperature);
  compat.force_adaptive_thinking =
      value.value("forceAdaptiveThinking", compat.force_adaptive_thinking);
  compat.supports_message_threads =
      value.value("supportsMessageThreads", compat.supports_message_threads);
  compat.send_session_affinity_headers =
      value.value("sendSessionAffinityHeaders", compat.send_session_affinity_headers);
  compat.session_affinity_format =
      string_or(value, "sessionAffinityFormat", compat.session_affinity_format);
  compat.prompt_cache_key_mode =
      string_or(value, "promptCacheKeyMode", compat.prompt_cache_key_mode);
  compat.supports_long_cache_retention =
      value.value("supportsLongCacheRetention", compat.supports_long_cache_retention);
}

ModelInfo model_from_json(const Json& value, const std::string& provider,
                          const std::string& provider_base, const std::string& provider_api,
                          const std::string& provider_key,
                          const std::vector<std::string>& provider_headers, bool provider_auth_header,
                          std::vector<ModelDiagnostic>& diagnostics,
                          const std::filesystem::path& source_path);

void add_builtin_defaults(std::vector<ModelInfo>& models) {
  // 1 MB 目录只在进程内解析一次；ModelRegistry::load 可能被反复调用。
  static const std::vector<ModelInfo> builtin = [] {
    static const std::string text = builtin_models_json();
    const Json root = Json::parse(text, nullptr, false);
    std::vector<ModelInfo> out;
    if (root.is_discarded() || !root.is_object()) {
      return out;
    }
    const auto entries = root.find("models");
    if (entries == root.end() || !entries->is_array()) {
      return out;
    }
    out.reserve(entries->size());
    for (const auto& entry : *entries) {
      if (!entry.is_object()) {
        continue;
      }
      const std::string provider = string_or(entry, "provider");
      if (provider.empty()) {
        continue;
      }
      std::vector<ModelDiagnostic> diagnostics;
      ModelInfo model = model_from_json(entry, provider, string_or(entry, "baseUrl"),
                                        string_or(entry, "api"), "", {}, false, diagnostics, {});
      if (!model.id.empty()) {
        out.push_back(std::move(model));
      }
    }
    return out;
  }();
  models.insert(models.end(), builtin.begin(), builtin.end());
}

ModelInfo model_from_json(const Json& value, const std::string& provider,
                          const std::string& provider_base, const std::string& provider_api,
                          const std::string& provider_key,
                          const std::vector<std::string>& provider_headers, bool provider_auth_header,
                          std::vector<ModelDiagnostic>& diagnostics,
                          const std::filesystem::path& source_path) {
  ModelInfo model;
  model.provider = provider;
  model.id = string_or(value, "id");
  model.name = string_or(value, "name", model.id);
  model.api = string_or(value, "api", provider_api);
  model.base_url = string_or(value, "baseUrl", provider_base);
  model.api_key = provider_key;
  model.region = string_or(value, "region");
  model.headers = provider_headers;
  model.bearer_auth = provider_auth_header;
  if (const auto headers = value.find("headers"); headers != value.end()) {
    model.headers = merge_headers(std::move(model.headers), parse_headers(*headers));
  }
  model.reasoning = bool_or(value, "reasoning", false);
  model.context_window = number_or(value, "contextWindow", 128'000);
  model.max_tokens = number_or(value, "maxTokens", 16'384);

  if (const auto input = value.find("input"); input != value.end() && input->is_array()) {
    for (const auto& item : *input) {
      if (item.is_string() && item.get<std::string>() == "image") {
        model.image_input = true;
      }
    }
  }
  if (const auto cost = value.find("cost"); cost != value.end() && cost->is_object()) {
    model.cost_input = double_or(*cost, "input", 0.0);
    model.cost_output = double_or(*cost, "output", 0.0);
    model.cost_cache_read = double_or(*cost, "cacheRead", 0.0);
    model.cost_cache_write = double_or(*cost, "cacheWrite", 0.0);
    if (const auto tiers = cost->find("tiers"); tiers != cost->end() && tiers->is_array()) {
      for (const auto& item : *tiers) {
        if (!item.is_object()) {
          continue;
        }
        CostTier tier;
        tier.input_tokens_above = number_or(item, "inputTokensAbove", -1);
        if (tier.input_tokens_above < 0) {
          continue;
        }
        tier.input = double_or(item, "input", 0.0);
        tier.output = double_or(item, "output", 0.0);
        tier.cache_read = double_or(item, "cacheRead", 0.0);
        tier.cache_write = double_or(item, "cacheWrite", 0.0);
        model.cost_tiers.push_back(std::move(tier));
      }
    }
  }
  if (const auto cache = value.find("promptCache"); cache != value.end() && cache->is_object()) {
    model.prompt_cache_short = number_or(*cache, "short", 0);
    model.prompt_cache_long = number_or(*cache, "long", 0);
  }
  if (const auto levels = value.find("thinkingLevelMap");
      levels != value.end() && levels->is_object()) {
    for (const auto& [level, mapped] : levels->items()) {
      if (mapped.is_string()) {
        model.thinking_level_map[level] = mapped.get<std::string>();
      } else if (mapped.is_null()) {
        model.thinking_level_map[level] = std::nullopt;
      }
    }
  }
  if (model.api == "openai-completions") {
    model.compat = detect_openai_compat(model.provider, model.base_url, model.reasoning);
  } else {
    if (model.api == "google-generative-ai") {
      model.compat.supports_strict_mode = gemini_supports_strict(model.id);
    } else if (model.api == "bedrock-converse-stream") {
      // Bedrock 上的 Kimi K3/K3.1 与 GLM 5.3 通过 flat reasoning_effort 控制思考。
      model.compat.bedrock_reasoning_effort =
          model.id.find("kimi-k3") != std::string::npos ||
          model.id.find("glm-5.3") != std::string::npos;
    }
    detect_session_affinity(model.compat, model.provider, model.base_url, model.api);
  }
  if (const auto compat = value.find("compat"); compat != value.end() && compat->is_object()) {
    apply_compat_json(model.compat, *compat);
  }
  if (const auto params = value.find("samplingParams");
      params != value.end() && params->is_object()) {
    model.sampling_params = *params;
  }
  if (const auto params = value.find("samplingParamsByThinkingLevel");
      params != value.end() && params->is_object()) {
    model.sampling_params_by_thinking_level = *params;
  }
  if (const auto limits = value.find("inputLimits"); limits != value.end() && limits->is_object()) {
    model.max_request_bytes = number_or(*limits, "maxRequestBytes", model.max_request_bytes);
    if (const auto images = limits->find("images");
        images != limits->end() && images->is_object()) {
      if (const auto resize = images->find("resize");
          resize != images->end() && resize->is_object()) {
        model.image_resize.max_width =
            number_or(*resize, "maxWidth", model.image_resize.max_width);
        model.image_resize.max_height =
            number_or(*resize, "maxHeight", model.image_resize.max_height);
        model.image_resize.max_bytes =
            number_or(*resize, "maxBytes", model.image_resize.max_bytes);
        model.image_resize.jpeg_quality = static_cast<int>(
            number_or(*resize, "jpegQuality", model.image_resize.jpeg_quality));
      }
    }
  }
  if (!is_supported_api(model.api)) {
    diagnostics.push_back(ModelDiagnostic{
        "warning", "models.json", pi::fs::to_utf8(source_path),
        "跳过 " + provider + "/" + model.id + "（不支持的 api: " + model.api + "）"});
    model.id.clear();
  }
  return model;
}

void apply_model_override(ModelInfo& model, const Json& value) {
  model.name = string_or(value, "name", model.name);
  model.reasoning = bool_or(value, "reasoning", model.reasoning);
  model.context_window = number_or(value, "contextWindow", model.context_window);
  model.max_tokens = number_or(value, "maxTokens", model.max_tokens);
  if (const auto input = value.find("input"); input != value.end() && input->is_array()) {
    model.image_input = false;
    for (const auto& item : *input) {
      if (item.is_string() && item.get<std::string>() == "image") {
        model.image_input = true;
      }
    }
  }
  if (const auto cost = value.find("cost"); cost != value.end() && cost->is_object()) {
    model.cost_input = double_or(*cost, "input", model.cost_input);
    model.cost_output = double_or(*cost, "output", model.cost_output);
    model.cost_cache_read = double_or(*cost, "cacheRead", model.cost_cache_read);
    model.cost_cache_write = double_or(*cost, "cacheWrite", model.cost_cache_write);
    if (const auto tiers = cost->find("tiers"); tiers != cost->end() && tiers->is_array()) {
      model.cost_tiers.clear();
      for (const auto& item : *tiers) {
        if (!item.is_object()) {
          continue;
        }
        CostTier tier;
        tier.input_tokens_above = number_or(item, "inputTokensAbove", -1);
        if (tier.input_tokens_above < 0) {
          continue;
        }
        tier.input = double_or(item, "input", 0.0);
        tier.output = double_or(item, "output", 0.0);
        tier.cache_read = double_or(item, "cacheRead", 0.0);
        tier.cache_write = double_or(item, "cacheWrite", 0.0);
        model.cost_tiers.push_back(std::move(tier));
      }
    }
  }
  if (const auto cache = value.find("promptCache"); cache != value.end() && cache->is_object()) {
    model.prompt_cache_short = number_or(*cache, "short", model.prompt_cache_short);
    model.prompt_cache_long = number_or(*cache, "long", model.prompt_cache_long);
  }
  if (const auto levels = value.find("thinkingLevelMap");
      levels != value.end() && levels->is_object()) {
    for (const auto& [level, mapped] : levels->items()) {
      if (mapped.is_string()) {
        model.thinking_level_map[level] = mapped.get<std::string>();
      } else if (mapped.is_null()) {
        model.thinking_level_map[level] = std::nullopt;
      }
    }
  }
  if (const auto compat = value.find("compat"); compat != value.end() && compat->is_object()) {
    apply_compat_json(model.compat, *compat);
  }
  if (const auto params = value.find("samplingParams");
      params != value.end() && params->is_object()) {
    for (const auto& [key, item] : params->items()) {
      model.sampling_params[key] = item;
    }
  }
  if (const auto params = value.find("samplingParamsByThinkingLevel");
      params != value.end() && params->is_object()) {
    for (const auto& [level, item] : params->items()) {
      if (item.is_object()) {
        for (const auto& [key, entry] : item.items()) {
          model.sampling_params_by_thinking_level[level][key] = entry;
        }
      }
    }
  }
  if (const auto limits = value.find("inputLimits"); limits != value.end() && limits->is_object()) {
    model.max_request_bytes = number_or(*limits, "maxRequestBytes", model.max_request_bytes);
    if (const auto images = limits->find("images");
        images != limits->end() && images->is_object()) {
      if (const auto resize = images->find("resize");
          resize != images->end() && resize->is_object()) {
        model.image_resize.max_width =
            number_or(*resize, "maxWidth", model.image_resize.max_width);
        model.image_resize.max_height =
            number_or(*resize, "maxHeight", model.image_resize.max_height);
        model.image_resize.max_bytes =
            number_or(*resize, "maxBytes", model.image_resize.max_bytes);
        model.image_resize.jpeg_quality = static_cast<int>(
            number_or(*resize, "jpegQuality", model.image_resize.jpeg_quality));
      }
    }
  }
  if (const auto headers = value.find("headers"); headers != value.end()) {
    model.headers = merge_headers(std::move(model.headers), parse_headers(*headers));
  }
}

// models.json 的类型错误目前会被 number_or/string_or 静默回退；这里提前
// 报告，避免 "contextWindow": "32000" 只表现为“模型不对”。
void validate_model_field_types(const Json& root, const std::filesystem::path& path,
                                std::vector<ModelDiagnostic>& diagnostics) {
  const auto providers = root.find("providers");
  if (providers == root.end() || !providers->is_object()) {
    return;
  }
  for (const auto& [provider, config] : providers->items()) {
    if (!config.is_object()) {
      continue;
    }
    const auto models = config.find("models");
    if (models == config.end() || !models->is_array()) {
      continue;
    }
    for (const auto& model : *models) {
      if (!model.is_object()) {
        continue;
      }
      const std::string id = string_or(model, "id");
      if (id.empty()) {
        continue;
      }
      const auto warn_type = [&](std::string_view field, std::string_view expected) {
        diagnostics.push_back(ModelDiagnostic{
            "warning", "models.json", pi::fs::to_utf8(path),
            provider + "/" + id + "." + std::string{field} + " 应为 " +
                std::string{expected} + "，已忽略"});
      };
      for (const char* field : {"contextWindow", "maxTokens"}) {
        const auto it = model.find(field);
        if (it != model.end() && !it->is_number()) {
          warn_type(field, "数字");
        }
      }
      for (const char* field : {"reasoning", "imageInput"}) {
        const auto it = model.find(field);
        if (it != model.end() && !it->is_boolean()) {
          warn_type(field, "布尔值");
        }
      }
      if (const auto cost = model.find("cost"); cost != model.end() && cost->is_object()) {
        for (const char* field : {"input", "output", "cacheRead", "cacheWrite"}) {
          const auto it = cost->find(field);
          if (it != cost->end() && !it->is_number()) {
            warn_type(std::string{"cost."} + field, "数字");
          }
        }
      }
    }
  }
}

void apply_provider_file(std::vector<ModelInfo>& models,
                         std::unordered_map<std::string, VirtualModel>& virtual_models,
                         const std::filesystem::path& path,
                         std::vector<ModelDiagnostic>& diagnostics) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return;
  }
  Json root;
  try {
    root = Json::parse(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  } catch (const std::exception& e) {
    diagnostics.push_back(ModelDiagnostic{"error", "models.json", pi::fs::to_utf8(path),
                                          "JSON 解析失败: " + std::string{e.what()}});
    return;
  }
  validate_model_field_types(root, path, diagnostics);
  if (const auto virtuals = root.find("virtualModels");
      virtuals != root.end() && virtuals->is_object()) {
    for (const auto& [name, value] : virtuals->items()) {
      if (!value.is_object()) {
        continue;
      }
      VirtualModel model;
      model.model = string_or(value, "model");
      model.thinking = string_or(value, "thinking");
      if (const auto fallbacks = value.find("fallbacks");
          fallbacks != value.end() && fallbacks->is_array()) {
        for (const auto& fallback : *fallbacks) {
          if (fallback.is_string()) {
            model.fallbacks.push_back(fallback.get<std::string>());
          }
        }
      }
      if (!name.empty() && !model.model.empty()) {
        virtual_models[lowercase(name)] = std::move(model);
      }
    }
  }

  const auto providers = root.find("providers");
  if (providers == root.end() || !providers->is_object()) {
    return;
  }

  for (auto it = providers->begin(); it != providers->end(); ++it) {
    if (!it->is_object()) {
      continue;
    }
    const std::string provider = it.key();
    const Json& config = *it;
    const auto defaults_it = provider_defaults().find(provider);
    const bool known = defaults_it != provider_defaults().end();

    std::string base_url =
        string_or(config, "baseUrl", known ? defaults_it->second.base_url : std::string{});
    std::string api = string_or(config, "api", known ? defaults_it->second.api : std::string{});
    std::string api_key = resolve_secret(string_or(config, "apiKey"));
    if (api_key.empty() && known) {
      api_key = platform::get_env(defaults_it->second.env_key).value_or(std::string{});
    }
    const std::vector<std::string> provider_headers =
        parse_headers(config.value("headers", Json::object()));
    const bool auth_header = bool_or(config, "authHeader", false);

    if (base_url.empty()) {
      diagnostics.push_back(ModelDiagnostic{"warning", "models.json", pi::fs::to_utf8(path),
                                            "provider " + provider + " 缺少 baseUrl"});
      continue;
    }
    if (!api.empty() && !is_supported_api(api)) {
      diagnostics.push_back(ModelDiagnostic{
          "warning", "models.json", pi::fs::to_utf8(path),
          "provider " + provider + " 使用不支持的 api: " + api});
      continue;
    }

    const auto apply_overrides = [&] {
      const auto overrides = config.find("modelOverrides");
      if (overrides == config.end() || !overrides->is_object()) {
        return;
      }
      for (const auto& [id, override] : overrides->items()) {
        if (!override.is_object()) {
          continue;
        }
        for (auto& model : models) {
          if (model.provider == provider && model.id == id) {
            apply_model_override(model, override);
            break;
          }
        }
      }
    };

    const auto list = config.find("models");
    if (list == config.end() || !list->is_array()) {
      // 只覆盖已知 provider 的 baseUrl/apiKey。
      for (auto& model : models) {
        if (model.provider == provider) {
          model.base_url = base_url;
          if (!api.empty()) {
            model.api = api;
          }
          if (!api_key.empty()) {
            model.api_key = api_key;
          }
          model.headers = merge_headers(std::move(model.headers), provider_headers);
          model.bearer_auth = auth_header;
        }
      }
      apply_overrides();
      continue;
    }

    for (const auto& entry : *list) {
      if (!entry.is_object() || string_or(entry, "id").empty()) {
        continue;
      }
      ModelInfo model = model_from_json(entry, provider, base_url, api, api_key,
                                        provider_headers, auth_header, diagnostics, path);
      if (model.id.empty()) {
        continue;
      }
      bool replaced = false;
      for (auto& existing : models) {
        if (existing.provider == model.provider && existing.id == model.id) {
          existing = std::move(model);
          replaced = true;
          break;
        }
      }
      if (!replaced) {
        models.push_back(std::move(model));
      }
    }
    apply_overrides();
  }
}

} // namespace

Json model_diagnostic_json(const ModelDiagnostic& diagnostic) {
  Json item = Json{{"severity", diagnostic.severity},
                   {"source", diagnostic.source},
                   {"message", diagnostic.message}};
  if (!diagnostic.path.empty()) {
    item["path"] = diagnostic.path;
  }
  return item;
}

std::string format_model_diagnostic(const ModelDiagnostic& diagnostic) {
  if (diagnostic.path.empty()) {
    return diagnostic.message;
  }
  return diagnostic.path + ": " + diagnostic.message;
}

ThinkingSelection resolve_thinking(const ModelInfo& model, std::string_view requested_level,
                                   bool enabled) {
  ThinkingSelection selection;
  if (!enabled || !model.reasoning || requested_level.empty() || requested_level == "off") {
    return selection;
  }
  selection.level = std::string{requested_level};
  if (!model.thinking_level_map.empty()) {
    const auto it = model.thinking_level_map.find(selection.level);
    if (it != model.thinking_level_map.end()) {
      if (!it->second) {
        selection.level = "off";
        return selection;
      }
      selection.thinking = true;
      selection.effort = *it->second;
      return selection;
    }
  }
  selection.thinking = true;
  selection.effort = normalize_effort(requested_level);
  return selection;
}

ModelRegistry ModelRegistry::load(const std::filesystem::path& agent_dir,
                                  const std::filesystem::path& project_dir,
                                  std::vector<ModelDiagnostic>& diagnostics, bool load_project) {
  ModelRegistry registry;
  add_builtin_defaults(registry.models_);

  if (!agent_dir.empty()) {
    apply_provider_file(registry.models_, registry.virtual_models_, agent_dir / "models.json",
                        diagnostics);
  }
  if (load_project && !project_dir.empty()) {
    apply_provider_file(registry.models_, registry.virtual_models_, project_dir / "models.json",
                        diagnostics);
  }
  return registry;
}

ModelRegistry ModelRegistry::load(const std::filesystem::path& agent_dir,
                                  const std::filesystem::path& project_dir,
                                  std::vector<std::string>& warnings, bool load_project) {
  std::vector<ModelDiagnostic> diagnostics;
  ModelRegistry registry = load(agent_dir, project_dir, diagnostics, load_project);
  warnings.reserve(warnings.size() + diagnostics.size());
  for (const auto& diagnostic : diagnostics) {
    warnings.push_back(format_model_diagnostic(diagnostic));
  }
  return registry;
}

const ModelInfo* ModelRegistry::find(std::string_view provider, std::string_view id) const {
  for (const auto& model : models_) {
    if (model.provider == provider && model.id == id) {
      return &model;
    }
  }
  return nullptr;
}

ModelResolveResult ModelRegistry::resolve(const std::string& pattern,
                                          const std::string& provider_filter) const {
  return resolve_impl(pattern, provider_filter, 0);
}

ModelResolveResult ModelRegistry::resolve_impl(const std::string& pattern,
                                               const std::string& provider_filter,
                                               int depth) const {
  ModelResolveResult result;
  std::string query = pattern;
  const std::size_t colon = query.rfind(':');
  if (colon != std::string::npos && colon + 1 < query.size()) {
    const std::string level = query.substr(colon + 1);
    if (level == "off" || level == "minimal" || level == "low" || level == "medium" ||
        level == "high" || level == "xhigh" || level == "max") {
      result.thinking_level = level;
      query = query.substr(0, colon);
    }
  }

  if (depth == 0 && provider_filter.empty() && !query.empty()) {
    const auto alias = virtual_models_.find(lowercase(query));
    if (alias != virtual_models_.end()) {
      ModelResolveResult target = resolve_impl(alias->second.model, "", 1);
      if (target.model != nullptr) {
        if (!alias->second.thinking.empty()) {
          target.thinking_level = alias->second.thinking;
        }
        for (const auto& fallback : alias->second.fallbacks) {
          ModelResolveResult resolved = resolve_impl(fallback, "", 1);
          if (resolved.model != nullptr) {
            target.fallbacks.push_back(resolved.model);
          }
        }
        return target;
      }
    }
  }

  std::string provider = provider_filter;
  std::string id = query;
  if (const std::size_t slash = query.find('/'); slash != std::string::npos) {
    provider = query.substr(0, slash);
    id = query.substr(slash + 1);
  }

  if (!provider.empty()) {
    if (const ModelInfo* exact = find(provider, id); exact != nullptr) {
      result.model = exact;
      return result;
    }
  } else {
    for (const auto& model : models_) {
      if (model.id == id) {
        result.model = &model;
        return result;
      }
    }
  }

  const std::string needle = lowercase(id);
  for (const auto& model : models_) {
    if (!provider.empty() && model.provider != provider) {
      continue;
    }
    if (lowercase(model.id).find(needle) != std::string::npos ||
        lowercase(model.name).find(needle) != std::string::npos) {
      result.model = &model;
      return result;
    }
  }
  return result;
}

std::vector<const ModelInfo*> ModelRegistry::search(const std::string& query) const {
  std::vector<const ModelInfo*> out;
  const std::string needle = lowercase(query);
  for (const auto& model : models_) {
    if (needle.empty() || lowercase(model.provider).find(needle) != std::string::npos ||
        lowercase(model.id).find(needle) != std::string::npos ||
        lowercase(model.name).find(needle) != std::string::npos) {
      out.push_back(&model);
    }
  }
  return out;
}

std::vector<const ModelInfo*>
ModelRegistry::match_patterns(const std::vector<std::string>& patterns) const {
  std::vector<const ModelInfo*> out;
  if (patterns.empty()) {
    out.reserve(models_.size());
    for (const auto& model : models_) {
      out.push_back(&model);
    }
    return out;
  }

  const auto strip_level = [](std::string pattern) {
    const std::size_t colon = pattern.rfind(':');
    if (colon == std::string::npos) {
      return pattern;
    }
    const std::string level = pattern.substr(colon + 1);
    if (level == "off" || level == "minimal" || level == "low" || level == "medium" ||
        level == "high" || level == "xhigh" || level == "max") {
      pattern.erase(colon);
    }
    return pattern;
  };

  for (const auto& model : models_) {
    const std::string full = model.provider + "/" + model.id;
    const std::string full_lower = lowercase(full);
    const std::string name_lower = lowercase(model.name);
    bool matched = false;
    for (const auto& raw : patterns) {
      const std::string pattern = strip_level(raw);
      if (pattern.empty()) {
        continue;
      }
      if (pi::base::glob_match(pattern, full) || pi::base::glob_match(pattern, model.id) ||
          pi::base::glob_match(pattern, model.name)) {
        matched = true;
        break;
      }
      const std::string needle = lowercase(pattern);
      if (full_lower.find(needle) != std::string::npos ||
          name_lower.find(needle) != std::string::npos) {
        matched = true;
        break;
      }
    }
    if (matched) {
      out.push_back(&model);
    }
  }
  return out;
}

bool expand_env_placeholders(std::string& value) {
  return expand_env_placeholders_impl(value);
}

std::string provider_env_key(std::string_view provider) {
  const auto it = provider_defaults().find(std::string{provider});
  return it == provider_defaults().end() ? std::string{} : it->second.env_key;
}

std::string format_token_count(std::int64_t tokens) {
  constexpr double kKi = 1000.0;
  constexpr double kMi = 1'000'000.0;
  char buffer[32];
  if (static_cast<double>(tokens) >= kMi) {
    std::snprintf(buffer, sizeof(buffer), "%.1fM", static_cast<double>(tokens) / kMi);
  } else if (static_cast<double>(tokens) >= kKi) {
    std::snprintf(buffer, sizeof(buffer), "%.1fK", static_cast<double>(tokens) / kKi);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(tokens));
  }
  std::string text = buffer;
  if (const std::size_t dot = text.find('.'); dot != std::string::npos) {
    std::size_t end = dot + 1;
    while (end < text.size() && std::isdigit(static_cast<unsigned char>(text[end])) != 0) {
      ++end;
    }
    const std::string_view fraction{text.data() + dot + 1, end - dot - 1};
    if (!fraction.empty() &&
        std::all_of(fraction.begin(), fraction.end(), [](char c) { return c == '0'; })) {
      text.erase(dot, end - dot);
    }
  }
  return text;
}

} // namespace pi::provider
