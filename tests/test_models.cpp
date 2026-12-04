#include "provider/models.hpp"
#include "platform/process.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>


namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-models-test-" + std::to_string(pi::platform::process_id()) + "-" +
            std::to_string(std::rand()));
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void write_file(const std::filesystem::path& path, std::string_view content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void test_models() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "models.json", R"json({
    "virtualModels": {
      "fast": {"model": "groq/llama-3.3-70b-versatile", "thinking": "low",
               "fallbacks": ["ollama/llama3.1:8b"]},
      "smart": {"model": "anthropic/claude-sonnet-4-5", "thinking": "high"}
    },
    "providers": {
      "ollama": {
        "baseUrl": "http://localhost:11434/v1",
        "api": "openai-completions",
        "apiKey": "ollama",
        "headers": {"X-Provider": "$PI_TEST_HEADER"},
        "authHeader": true,
        "models": [
          {
            "id": "qwen2.5-coder:7b",
            "name": "Qwen Coder",
            "contextWindow": 32768,
            "maxTokens": 4096,
            "reasoning": true,
            "input": ["text", "image"],
            "cost": {
              "input": 1.5,
              "output": 2.5,
              "cacheRead": 0.1,
              "cacheWrite": 0.2,
              "tiers": [
                {"inputTokensAbove": 1000, "input": 3.0, "output": 4.0,
                 "cacheRead": 0.2, "cacheWrite": 0.4}
              ]
            },
            "promptCache": {"short": 300, "long": 3600},
            "thinkingLevelMap": {
              "minimal": null,
              "low": "low",
              "medium": null,
              "high": "high",
              "xhigh": null,
              "max": "max"
            },
            "compat": {
              "supportsReasoningEffort": false,
              "maxTokensField": "max_completion_tokens",
              "requiresReasoningContentOnAssistantMessages": true,
              "thinkingFormat": "openai"
            },
            "samplingParams": {"temperature": 0.2, "top_p": 0.9},
            "samplingParamsByThinkingLevel": {"high": {"temperature": 0.7}},
            "inputLimits": {"maxRequestBytes": 123456,
                            "images": {"resize": {"maxWidth": 2000, "maxHeight": 1000,
                                                  "maxBytes": 4000000, "jpegQuality": 75}}},
            "headers": {"X-Model": "model-value", "X-Provider": "model-override"}
          }
        ]
      },
      "command": {
        "baseUrl": "http://localhost:1/v1",
        "api": "openai-completions",
        "apiKey": "!printf command-key",
        "models": [{"id": "cmd-model"}]
      },
      "literal": {
        "baseUrl": "http://localhost:2/v1",
        "api": "openai-completions",
        "apiKey": "$!literal-key",
        "models": [{"id": "lit-model"}]
      },
      "plain": {
        "baseUrl": "http://localhost:3/v1",
        "api": "openai-completions",
        "apiKey": "plain-key",
        "models": [{"id": "plain-model", "reasoning": true}]
      },
      "deepseek": {
        "baseUrl": "https://proxy.example.com",
        "apiKey": "$PI_TEST_MODEL_KEY",
        "modelOverrides": {
          "deepseek-flash": {
            "name": "DeepSeek Flash Override",
            "contextWindow": 500000,
            "cost": {"input": 0.5},
            "thinkingLevelMap": {"high": "max"},
            "compat": {"thinkingFormat": "deepseek"},
            "samplingParams": {"top_k": 5},
            "headers": {"X-Override": "yes"}
          },
          "missing-model": {"name": "ignored"}
        }
      }
    }
  })json");

  pi::platform::set_env("PI_TEST_MODEL_KEY", "secret-key");
  pi::platform::set_env("PI_TEST_HEADER", "provider-value");
  std::vector<std::string> warnings;
  const auto registry = pi::provider::ModelRegistry::load(agent, dir.path / ".pi", warnings);
  check(warnings.empty(), "models: 无警告");

  const auto fast = registry.resolve("fast", "");
  check(fast.model != nullptr && fast.model->provider == "groq" &&
            fast.thinking_level == "low",
        "models: 虚拟模型别名");
  check(fast.fallbacks.size() == 1 && fast.fallbacks[0]->provider == "ollama",
        "models: 虚拟模型 fallback");

  const auto groq = registry.resolve("groq/llama-3.3-70b-versatile", "");
  check(groq.model != nullptr && groq.model->context_window == 131'072,
        "models: 内置 Groq 模型");
  const auto builtin_ollama = registry.resolve("ollama/llama3.1:8b", "");
  check(builtin_ollama.model != nullptr, "models: 内置 Ollama 模型");

  const auto ollama = registry.resolve("ollama/qwen2.5-coder:7b", "");
  check(ollama.model != nullptr, "models: 解析 provider/id");
  if (ollama.model != nullptr) {
    check(ollama.model->provider == "ollama", "models: provider");
    check(ollama.model->context_window == 32768, "models: contextWindow");
    check(ollama.model->max_tokens == 4096, "models: maxTokens");
    check(ollama.model->reasoning, "models: reasoning");
    check(ollama.model->image_input, "models: image input");
    check(ollama.model->cost_input == 1.5, "models: cost");
    check(ollama.model->prompt_cache_short == 300, "models: promptCache short");
    check(ollama.model->prompt_cache_long == 3600, "models: promptCache long");
    check(ollama.thinking_level.empty(), "models: 非 thinking 后缀");
    check(ollama.model->thinking_level_map.size() == 6, "models: thinkingLevelMap");
    check(!ollama.model->compat.supports_reasoning_effort, "models: compat reasoning effort");
    check(ollama.model->compat.max_tokens_field == "max_completion_tokens",
          "models: compat maxTokensField");
    check(ollama.model->compat.requires_reasoning_content, "models: compat reasoning content");
    check(ollama.model->compat.thinking_format == "openai", "models: compat thinkingFormat");
    check(ollama.model->cost_tiers.size() == 1 &&
              ollama.model->cost_tiers[0].input_tokens_above == 1000 &&
              ollama.model->cost_tiers[0].input == 3.0,
          "models: cost tiers");
    check(ollama.model->sampling_params.value("temperature", 0.0) == 0.2,
          "models: samplingParams");
    check(ollama.model->sampling_params_by_thinking_level["high"].value("temperature", 0.0) ==
              0.7,
          "models: samplingParamsByThinkingLevel");
    check(ollama.model->max_request_bytes == 123456, "models: inputLimits maxRequestBytes");
    check(ollama.model->image_resize.active(), "models: inputLimits images.resize");
    check(ollama.model->image_resize.max_width == 2000 &&
              ollama.model->image_resize.max_height == 1000 &&
              ollama.model->image_resize.max_bytes == 4000000 &&
              ollama.model->image_resize.jpeg_quality == 75,
          "models: inputLimits images.resize 字段");
    check(ollama.model->bearer_auth, "models: authHeader");
    bool provider_header = false;
    bool model_header = false;
    for (const auto& header : ollama.model->headers) {
      if (header == "X-Provider: model-override") {
        provider_header = true;
      }
      if (header == "X-Model: model-value") {
        model_header = true;
      }
    }
    check(provider_header, "models: model headers 覆盖 provider");
    check(model_header, "models: model headers 追加");

    const auto high = pi::provider::resolve_thinking(*ollama.model, "high", true);
    check(high.thinking && high.level == "high" && high.effort == "high",
          "models: thinkingLevelMap 命中");
    const auto medium = pi::provider::resolve_thinking(*ollama.model, "medium", true);
    check(!medium.thinking && medium.level == "off", "models: thinkingLevelMap null 关闭");
    const auto disabled = pi::provider::resolve_thinking(*ollama.model, "high", false);
    check(!disabled.thinking && disabled.level == "off", "models: thinking 显式关闭");
  }

  const auto command = registry.resolve("command/cmd-model", "");
  check(command.model != nullptr && command.model->api_key == "command-key",
        "models: !command apiKey");
  const auto literal = registry.resolve("literal/lit-model", "");
  check(literal.model != nullptr && literal.model->api_key == "!literal-key",
        "models: $! 转义");

  const auto plain = registry.resolve("plain/plain-model", "");
  check(plain.model != nullptr && plain.model->thinking_level_map.empty(),
        "models: 无 thinkingLevelMap");
  if (plain.model != nullptr) {
    const auto legacy = pi::provider::resolve_thinking(*plain.model, "minimal", true);
    check(legacy.thinking && legacy.effort == "low", "models: 无 map 时保持旧映射");
  }

  const auto deepseek = registry.resolve("deepseek-flash", "");
  check(deepseek.model != nullptr, "models: 内置默认模型");
  if (deepseek.model != nullptr) {
    check(deepseek.model->base_url == "https://proxy.example.com", "models: provider baseUrl 覆盖");
    check(deepseek.model->api_key == "secret-key", "models: $ENV apiKey");
    check(deepseek.model->name == "DeepSeek Flash Override", "models: modelOverrides name");
    check(deepseek.model->context_window == 500000, "models: modelOverrides contextWindow");
    check(deepseek.model->cost_input == 0.5, "models: modelOverrides cost 合并");
    check(deepseek.model->compat.thinking_format == "deepseek",
          "models: modelOverrides compat");
    check(deepseek.model->sampling_params.value("top_k", 0) == 5,
          "models: modelOverrides samplingParams");
    bool override_header = false;
    for (const auto& header : deepseek.model->headers) {
      if (header == "X-Override: yes") {
        override_header = true;
      }
    }
    check(override_header, "models: modelOverrides headers");
    const auto mapped = pi::provider::resolve_thinking(*deepseek.model, "high", true);
    check(mapped.thinking && mapped.effort == "max", "models: modelOverrides thinkingLevelMap");
  }

  const auto thinking = registry.resolve("deepseek-flash:high", "");
  check(thinking.model != nullptr && thinking.thinking_level == "high", "models: thinking 后缀");

  const auto fuzzy = registry.resolve("sonnet", "");
  check(fuzzy.model != nullptr && fuzzy.model->id.find("sonnet") != std::string::npos,
        "models: 名称模糊匹配");

  const auto search = registry.search("qwen");
  bool searched_custom = false;
  for (const auto* model : search) {
    if (model->provider == "ollama" && model->id == "qwen2.5-coder:7b") {
      searched_custom = true;
    }
  }
  check(search.size() > 1 && searched_custom, "models: 搜索");
  check(registry.search("no-such-model").empty(), "models: 搜索无结果");

  const auto globbed = registry.match_patterns({"deepseek/*"});
  bool globbed_flash = false;
  bool globbed_pro = false;
  for (const auto* model : globbed) {
    if (model->provider == "deepseek" && model->id == "deepseek-flash") {
      globbed_flash = true;
    }
    if (model->provider == "deepseek" && model->id == "deepseek-v4-pro") {
      globbed_pro = true;
    }
  }
  check(globbed_flash && globbed_pro, "models: --models 通配 provider/*");
  const auto sonnet = registry.match_patterns({"*sonnet*"});
  bool sonnet_builtin = false;
  for (const auto* model : sonnet) {
    if (model->provider == "anthropic" && model->id == "claude-sonnet-4-5") {
      sonnet_builtin = true;
    }
  }
  check(sonnet.size() > 1 && sonnet_builtin, "models: --models 名称通配");
  const auto levelled = registry.match_patterns({"command/cmd-model:high"});
  check(levelled.size() == 1 && levelled[0]->id == "cmd-model",
        "models: --models 忽略 thinking 后缀");
  check(registry.match_patterns({"no-such-model"}).empty(), "models: --models 无匹配");
  check(registry.match_patterns({}).size() == registry.all().size(),
        "models: --models 空列表返回全部");

  check(pi::provider::format_token_count(1'000'000) == "1M", "models: token 格式 M");
  check(pi::provider::format_token_count(131'100) == "131.1K", "models: token 格式 K");

  pi::platform::unset_env("PI_TEST_MODEL_KEY");
}

void test_project_override() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "models.json", R"json({
    "providers": {"custom": {"baseUrl": "http://a", "api": "openai-completions",
      "models": [{"id": "m", "contextWindow": 1000}]}}
  })json");
  write_file(dir.path / ".pi" / "models.json", R"json({
    "providers": {"custom": {"baseUrl": "http://b", "api": "openai-completions",
      "models": [{"id": "m", "contextWindow": 2000}]}}
  })json");

  std::vector<std::string> warnings;
  const auto registry = pi::provider::ModelRegistry::load(agent, dir.path / ".pi", warnings);
  const auto model = registry.resolve("custom/m", "");
  check(model.model != nullptr && model.model->context_window == 2000, "models: 项目覆盖全局");
  check(model.model != nullptr && model.model->base_url == "http://b", "models: 项目 baseUrl");
}

void test_compat_detection() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "models.json", R"json({
    "providers": {
      "openai": {
        "baseUrl": "https://api.openai.com/v1",
        "api": "openai-completions",
        "apiKey": "k",
        "models": [
          {"id": "reasoning-model", "reasoning": true},
          {"id": "plain-model"}
        ]
      },
      "local": {
        "baseUrl": "http://localhost:9999/v1",
        "api": "openai-completions",
        "apiKey": "k",
        "models": [{"id": "m", "compat": {"maxTokensField": "max_tokens",
                                          "supportsUsageInStreaming": false,
                                          "supportsStore": false,
                                          "thinkingFormat": "deepseek"}}]
      },
      "openrouter": {
        "baseUrl": "https://openrouter.ai/api/v1",
        "api": "openai-completions",
        "apiKey": "k",
        "models": [{"id": "auto"}]
      },
      "openrouter-anthropic": {
        "baseUrl": "https://openrouter.ai/api",
        "api": "anthropic-messages",
        "apiKey": "k",
        "models": [{"id": "claude"}]
      },
      "openrouter-responses": {
        "baseUrl": "https://openrouter.ai/api/v1",
        "api": "openai-responses",
        "apiKey": "k",
        "models": [{"id": "resp"}]
      },
      "affinity-proxy": {
        "baseUrl": "https://proxy.example.com/v1",
        "api": "openai-completions",
        "apiKey": "k",
        "models": [{"id": "m", "compat": {
          "sendSessionAffinityHeaders": true,
          "sessionAffinityFormat": "openai-nosession",
          "promptCacheKeyMode": "enabled",
          "supportsLongCacheRetention": false
        }}]
      }
    }
  })json");

  std::vector<std::string> warnings;
  const auto registry = pi::provider::ModelRegistry::load(agent, {}, warnings);
  const auto reasoning = registry.resolve("openai/reasoning-model", "");
  check(reasoning.model != nullptr, "compat: openai reasoning 模型");
  if (reasoning.model != nullptr) {
    check(reasoning.model->compat.supports_store, "compat: openai store");
    check(reasoning.model->compat.supports_developer_role, "compat: openai developer role");
    check(reasoning.model->compat.supports_usage_in_streaming, "compat: openai usage streaming");
    check(reasoning.model->compat.max_tokens_field == "max_completion_tokens",
          "compat: openai maxTokensField");
    check(reasoning.model->compat.thinking_format == "openai", "compat: openai thinkingFormat");
  }
  const auto plain = registry.resolve("openai/plain-model", "");
  check(plain.model != nullptr && !plain.model->compat.supports_developer_role,
        "compat: 非 reasoning 不用 developer");

  const auto local = registry.resolve("local/m", "");
  check(local.model != nullptr, "compat: 自定义 provider");
  if (local.model != nullptr) {
    check(!local.model->compat.supports_store, "compat: 显式 store 覆盖");
    check(!local.model->compat.supports_usage_in_streaming, "compat: 显式 usage 覆盖");
    check(local.model->compat.max_tokens_field == "max_tokens", "compat: 显式 maxTokensField");
    check(local.model->compat.thinking_format == "deepseek", "compat: 显式 thinkingFormat");
    check(!local.model->compat.send_session_affinity_headers,
          "compat: 非 OpenRouter 默认不发会话亲和");
    check(local.model->compat.session_affinity_format == "openai",
          "compat: 非 OpenRouter 默认 openai 格式");
  }

  const auto openrouter = registry.resolve("openrouter/auto", "");
  check(openrouter.model != nullptr && openrouter.model->compat.send_session_affinity_headers &&
            openrouter.model->compat.session_affinity_format == "openrouter",
        "compat: OpenRouter 默认会话亲和");

  const auto anthropic_or = registry.resolve("openrouter-anthropic/claude", "");
  check(anthropic_or.model != nullptr &&
            anthropic_or.model->compat.send_session_affinity_headers &&
            anthropic_or.model->compat.session_affinity_format == "openrouter",
        "compat: OpenRouter Anthropic 会话亲和");

  const auto responses_or = registry.resolve("openrouter-responses/resp", "");
  check(responses_or.model != nullptr &&
            responses_or.model->compat.session_affinity_format == "openrouter",
        "compat: OpenRouter Responses 格式");

  const auto affinity = registry.resolve("affinity-proxy/m", "");
  check(affinity.model != nullptr && affinity.model->compat.send_session_affinity_headers &&
            affinity.model->compat.session_affinity_format == "openai-nosession",
        "compat: 显式会话亲和覆盖");
  check(affinity.model != nullptr && affinity.model->compat.prompt_cache_key_mode == "enabled" &&
            !affinity.model->compat.supports_long_cache_retention,
        "compat: prompt cache 字段覆盖");
}

void test_catalog() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  std::filesystem::create_directories(agent);

  pi::platform::unset_env("CLOUDFLARE_ACCOUNT_ID");
  pi::platform::unset_env("CLOUDFLARE_GATEWAY_ID");
  std::vector<std::string> warnings;
  const auto registry = pi::provider::ModelRegistry::load(agent, {}, warnings);
  check(warnings.empty(), "catalog: 无警告");
  check(registry.all().size() > 1000, "catalog: 模型数量");

  const auto sonnet = registry.resolve("anthropic/claude-sonnet-4-5", "");
  check(sonnet.model != nullptr, "catalog: anthropic 模型");
  if (sonnet.model != nullptr) {
    check(sonnet.model->api == "anthropic-messages", "catalog: anthropic api");
    check(sonnet.model->reasoning, "catalog: anthropic reasoning");
    check(sonnet.model->cost_input > 0.0, "catalog: anthropic 价格");
    check(sonnet.model->max_tokens == 64'000, "catalog: anthropic maxTokens");
  }

  const auto gemini = registry.resolve("google/gemini-2.5-pro", "");
  check(gemini.model != nullptr && gemini.model->api == "google-generative-ai",
        "catalog: google api");

  check(registry.all().size() >= 1500, "catalog: 含 Bedrock 目录");
  const auto nova = registry.resolve("amazon-bedrock/amazon.nova-2-lite-v1:0", "");
  check(nova.model != nullptr && nova.model->api == "bedrock-converse-stream",
        "catalog: bedrock api");
  check(nova.model != nullptr &&
            nova.model->base_url.find("bedrock-runtime.") != std::string::npos,
        "catalog: bedrock baseUrl");
  check(nova.model != nullptr && nova.model->max_tokens == 65'535,
        "catalog: bedrock maxTokens");

  const auto grok = registry.resolve("xai/grok-4.3", "");
  check(grok.model != nullptr && grok.model->api == "openai-responses", "catalog: xai api");
  check(grok.model != nullptr && !grok.model->cost_tiers.empty(), "catalog: xai 阶梯价");

  const auto flash = registry.resolve("deepseek/deepseek-flash", "");
  check(flash.model != nullptr && flash.model->compat.thinking_format == "deepseek",
        "catalog: deepseek compat");
  check(flash.model != nullptr && flash.model->thinking_level_map.contains("minimal") &&
            !flash.model->thinking_level_map.at("minimal").has_value(),
        "catalog: deepseek thinkingLevelMap");
  check(flash.model != nullptr && flash.model->image_resize.active(),
        "catalog: deepseek image resize");
  check(flash.model != nullptr && !flash.model->compat.supports_store &&
            !flash.model->compat.supports_developer_role,
        "catalog: deepseek store/developer");

  const auto zai = registry.resolve("zai/glm-4.7", "");
  check(zai.model != nullptr && zai.model->compat.thinking_format == "zai" &&
            zai.model->compat.max_tokens_field == "max_tokens" &&
            !zai.model->compat.supports_store &&
            !zai.model->compat.supports_reasoning_effort,
        "catalog: zai compat");

  const auto together = registry.resolve("together/MiniMaxAI/MiniMax-M3", "");
  check(together.model != nullptr && together.model->compat.thinking_format == "together",
        "catalog: together compat");

  const auto groq = registry.resolve("groq/llama-3.1-8b-instant", "");
  check(groq.model != nullptr && groq.model->compat.supports_store &&
            groq.model->compat.max_tokens_field == "max_completion_tokens" &&
            groq.model->compat.thinking_format == "openai",
        "catalog: groq compat 检测");

  const auto openrouter = registry.resolve("openrouter/anthropic/claude-sonnet-4.5", "");
  check(openrouter.model != nullptr && openrouter.model->provider == "openrouter",
        "catalog: openrouter 模型");
  check(openrouter.model != nullptr &&
            openrouter.model->compat.send_session_affinity_headers &&
            openrouter.model->compat.session_affinity_format == "openrouter",
        "catalog: openrouter 会话亲和");

  check(registry.resolve("mistral/mistral-large-latest", "").model != nullptr,
        "catalog: extra mistral");
  check(registry.resolve("lmstudio/local-model", "").model != nullptr,
        "catalog: extra lmstudio");

  // Cloudflare 的 baseUrl 依赖环境变量；加载时保留占位符，请求前再展开。
  const auto cloudflare =
      registry.resolve("cloudflare-workers-ai/@cf/meta/llama-3.3-70b-instruct-fp8-fast", "");
  check(cloudflare.model != nullptr &&
            cloudflare.model->base_url.find("{CLOUDFLARE_ACCOUNT_ID}") != std::string::npos,
        "catalog: baseUrl 保留占位符");

  std::string expandable = "https://example.com/{PI_TEST_EXPAND_KEY}";
  check(!pi::provider::expand_env_placeholders(expandable), "catalog: 缺少环境变量");
  pi::platform::set_env("PI_TEST_EXPAND_KEY", "value");
  expandable = "https://example.com/{PI_TEST_EXPAND_KEY}";
  check(pi::provider::expand_env_placeholders(expandable) &&
            expandable == "https://example.com/value",
        "catalog: baseUrl 环境变量展开");
  pi::platform::unset_env("PI_TEST_EXPAND_KEY");

  check(pi::provider::provider_env_key("groq") == "GROQ_API_KEY", "catalog: groq env");
  check(pi::provider::provider_env_key("openrouter") == "OPENROUTER_API_KEY",
        "catalog: openrouter env");
  check(pi::provider::provider_env_key("unknown-provider").empty(), "catalog: 未知 provider env");
}

void test_type_diagnostics() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "models.json", R"json({
    "providers": {
      "openrouter": {
        "models": [
          {"id": "bad-types", "contextWindow": "32000", "maxTokens": 4096,
           "reasoning": "yes", "cost": {"input": "1.5", "output": 2.0}}
        ]
      }
    }
  })json");
  std::vector<std::string> warnings;
  (void)pi::provider::ModelRegistry::load(agent, {}, warnings);
  bool context_type = false;
  bool reasoning_type = false;
  bool cost_type = false;
  for (const auto& warning : warnings) {
    if (warning.find("contextWindow") != std::string::npos) {
      context_type = true;
    }
    if (warning.find("reasoning") != std::string::npos) {
      reasoning_type = true;
    }
    if (warning.find("cost.input") != std::string::npos) {
      cost_type = true;
    }
  }
  check(context_type, "models diagnostics: contextWindow 类型");
  check(reasoning_type, "models diagnostics: reasoning 类型");
  check(cost_type, "models diagnostics: cost.input 类型");

  std::vector<pi::provider::ModelDiagnostic> diagnostics;
  (void)pi::provider::ModelRegistry::load(agent, {}, diagnostics);
  check(!diagnostics.empty(), "models diagnostics: 结构化诊断非空");
  if (!diagnostics.empty()) {
    const auto& first = diagnostics.front();
    check(first.severity == "warning", "models diagnostics: severity");
    check(first.source == "models.json", "models diagnostics: source");
    check(!first.path.empty() && first.path.ends_with("models.json"),
          "models diagnostics: path");
    const auto json = pi::provider::model_diagnostic_json(first);
    check(json.value("severity", "") == "warning", "models diagnostics: JSON severity");
    check(json.value("path", "") == first.path, "models diagnostics: JSON path");
    check(!json.contains("message") || json["message"].get<std::string>() == first.message,
          "models diagnostics: JSON message");
    check(pi::provider::format_model_diagnostic(first).find(first.path) == 0,
          "models diagnostics: 文本含路径");
  }
}

void test_gemini_strict() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  write_file(agent / "models.json", R"json({
    "providers": {
      "google": {
        "models": [
          {"id": "gemini-3-pro"},
          {"id": "vendor-gemini-4-argon"},
          {"id": "gemini-2.5-pro"},
          {"id": "gemini-3-flash", "compat": {"supportsStrictMode": false}}
        ]
      }
    }
  })json");
  std::vector<pi::provider::ModelDiagnostic> diagnostics;
  const auto registry = pi::provider::ModelRegistry::load(agent, {}, diagnostics);
  check(diagnostics.empty(), "gemini strict: 无诊断");
  const auto strict = registry.resolve("google/gemini-3-pro", "");
  check(strict.model != nullptr && strict.model->compat.supports_strict_mode,
        "gemini strict: gemini-3 默认开启");
  const auto prefixed = registry.resolve("google/vendor-gemini-4-argon", "");
  check(prefixed.model != nullptr && prefixed.model->compat.supports_strict_mode,
        "gemini strict: 带前缀的 gemini-4 开启");
  const auto legacy = registry.resolve("google/gemini-2.5-pro", "");
  check(legacy.model != nullptr && !legacy.model->compat.supports_strict_mode,
        "gemini strict: gemini-2.5 关闭");
  const auto overridden = registry.resolve("google/gemini-3-flash", "");
  check(overridden.model != nullptr && !overridden.model->compat.supports_strict_mode,
        "gemini strict: models.json 可显式关闭");
}

void test_bedrock_reasoning_effort() {
  TempDir dir;
  std::vector<pi::provider::ModelDiagnostic> diagnostics;
  const auto registry = pi::provider::ModelRegistry::load({}, {}, diagnostics);
  const auto kimi = registry.resolve("amazon-bedrock/global.moonshotai.kimi-k3.1", "");
  check(kimi.model != nullptr && kimi.model->compat.bedrock_reasoning_effort,
        "bedrock: Kimi K3.1 使用 reasoning_effort");
  const auto glm = registry.resolve("amazon-bedrock/global.zai.glm-5.3", "");
  check(glm.model != nullptr && glm.model->compat.bedrock_reasoning_effort,
        "bedrock: GLM 5.3 使用 reasoning_effort");
  const auto claude = registry.resolve("amazon-bedrock/anthropic.claude-fable-5", "");
  check(claude.model != nullptr && !claude.model->compat.bedrock_reasoning_effort,
        "bedrock: Claude 不发送 flat reasoning_effort");
}

} // namespace

int main() {
  test_models();
  test_project_override();
  test_compat_detection();
  test_catalog();
  test_type_diagnostics();
  test_gemini_strict();
  test_bedrock_reasoning_effort();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("models: all checks passed");
  return 0;
}
