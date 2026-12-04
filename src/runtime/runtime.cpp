#include "runtime/runtime.hpp"
#include "base/fs.hpp"

#include "agent/event_json.hpp"
#include "auth/auth.hpp"
#include "config/paths.hpp"
#include "config/tool_filter.hpp"
#include "context/prompt.hpp"
#include "context/settings.hpp"
#include "context/transcript.hpp"
#include "extension/extension.hpp"
#include "plugin/host.hpp"
#include "plugin/status.hpp"
#include "provider/request_json.hpp"
#include "provider/stream_event_batcher.hpp"
#include "provider/stream_event_json.hpp"
#include "tool/tool_search.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace pi::runtime {

using namespace pi::config;
using namespace pi::auth;

namespace {

std::string canonical_api(std::string api) {
  if (api == "bedrock") {
    return "bedrock-converse-stream";
  }
  if (api == "google") {
    return "google-generative-ai";
  }
  if (api == "openai") {
    return "openai-completions";
  }
  if (api == "anthropic") {
    return "anthropic-messages";
  }
  return api;
}

struct CacheResolution {
  provider::CacheRetention retention = provider::CacheRetention::None;
  std::int64_t ttl_ms = 0;
};

CacheResolution resolve_cache(const Options& options, const context::Settings& settings,
                              const provider::ModelInfo& model) {
  std::string retention = options.cache_retention;
  if (!options.cache_retention_set && !settings.cache_retention.empty()) {
    retention = settings.cache_retention;
  }
  if (retention.empty()) {
    // Anthropic 有显式 cache_control；其他 provider 只有在声明了 promptCache
    // 时才启用空闲预热（缓存本身可能由 provider 自动管理）。
    if (model.api == "anthropic-messages" || model.prompt_cache_short > 0) {
      retention = "short";
    } else if (model.prompt_cache_long > 0) {
      retention = "long";
    } else {
      retention = "none";
    }
  }
  if (retention == "long" && model.prompt_cache_long <= 0) {
    retention = model.prompt_cache_short > 0 ? "short" : "none";
  }

  CacheResolution out;
  if (retention == "short") {
    out.retention = provider::CacheRetention::Short;
    out.ttl_ms = model.prompt_cache_short > 0 ? model.prompt_cache_short * 1000 : 0;
  } else if (retention == "long") {
    out.retention = provider::CacheRetention::Long;
    out.ttl_ms = model.prompt_cache_long * 1000;
  }
  return out;
}

std::string cache_warming_mode(const Options& options, const context::Settings& settings) {
  std::string mode = options.cache_warming;
  if (!options.cache_warming_set && !settings.cache_warming.empty()) {
    mode = settings.cache_warming;
  }
  if (mode.empty()) {
    mode = "idle";
  }
  if (mode != "off" && mode != "idle" && mode != "streaming") {
    mode = "idle";
  }
  return mode;
}

std::optional<std::pair<std::string, std::string>>
last_model_change(const session::Session& session) {
  const auto branch = session.active_branch();
  for (auto it = branch.rbegin(); it != branch.rend(); ++it) {
    const session::Entry* entry = *it;
    if (!entry->is("model_change")) {
      continue;
    }
    const auto& raw = entry->raw();
    const std::string provider = raw.value("provider", "");
    const std::string model = raw.value("modelId", "");
    if (!provider.empty() && !model.empty()) {
      return std::make_pair(provider, model);
    }
  }
  return std::nullopt;
}

std::optional<std::string> last_thinking_level(const session::Session& session) {
  const auto branch = session.active_branch();
  for (auto it = branch.rbegin(); it != branch.rend(); ++it) {
    const session::Entry* entry = *it;
    if (!entry->is("thinking_level_change")) {
      continue;
    }
    const std::string level = entry->raw().value("thinkingLevel", "");
    if (!level.empty()) {
      return level;
    }
  }
  return std::nullopt;
}

const char* agent_event_name(agent::AgentEvent::Kind kind) noexcept {
  using Kind = agent::AgentEvent::Kind;
  switch (kind) {
  case Kind::AgentStart:
    return "agent_start";
  case Kind::TurnStart:
    return "turn_start";
  case Kind::MessageStart:
    return "message_start";
  case Kind::MessageDelta:
    return "message_update";
  case Kind::MessageEnd:
    return "message_end";
  case Kind::ToolStart:
    return "tool_execution_start";
  case Kind::ToolUpdate:
    return "tool_execution_update";
  case Kind::ToolEnd:
    return "tool_execution_end";
  case Kind::CompactionStart:
    return "compaction_start";
  case Kind::CompactionEnd:
    return "compaction_end";
  case Kind::AutoRetryStart:
    return "auto_retry_start";
  case Kind::AutoRetryEnd:
    return "auto_retry_end";
  case Kind::TurnEnd:
    return "turn_end";
  case Kind::AgentEnd:
    return "agent_end";
  }
  return nullptr;
}

provider::Json model_select_json(const provider::ModelInfo& model) {
  return provider::Json{
      {"id", model.id},
      {"name", model.name},
      {"provider", model.provider},
      {"api", model.api},
      {"reasoning", model.reasoning},
      {"contextWindow", model.context_window},
      {"maxTokens", model.max_tokens},
      {"input", model.image_input ? provider::Json::array({"text", "image"})
                                  : provider::Json::array({"text"})}};
}

struct ProviderBuild {
  provider::Api api = provider::Api::OpenAiCompletions;
  provider::Config config;
  std::string api_name = "openai-completions";
};

Result<ProviderBuild> prepare_provider(const Options& options, const provider::ModelInfo& model,
                                       const std::filesystem::path& agent_dir,
                                       const std::string& session_id,
                                       const std::shared_ptr<provider::ThreadState>& threads,
                                       bool allow_overrides = true) {
  ProviderBuild out;
  // fallback 模型不应继承主模型的 --api/--api-key/--base-url 覆盖。
  const bool api_override = allow_overrides && options.api_set;
  const bool key_override = allow_overrides && options.api_key_set;
  const bool base_override = allow_overrides && options.base_url_set;
  const std::string api = canonical_api(api_override ? options.api : model.api);
  out.api_name = api;

  if (api == "anthropic-messages") {
    out.api = provider::Api::AnthropicMessages;
  } else if (api == "openai-responses") {
    out.api = provider::Api::OpenAiResponses;
  } else if (api == "google-generative-ai") {
    out.api = provider::Api::GoogleGenerativeAi;
  } else if (api == "azure-openai-completions") {
    out.api = provider::Api::AzureOpenAiCompletions;
  } else if (api == "azure-openai-responses") {
    out.api = provider::Api::AzureOpenAiResponses;
  } else if (api == "bedrock-converse-stream") {
    out.api = provider::Api::AwsBedrock;
  } else {
    out.api = provider::Api::OpenAiCompletions;
  }

  const bool uses_aws = api == "bedrock-converse-stream";
  std::string api_key;
  std::optional<AuthCredential> auth_credential;
  if (!uses_aws) {
    api_key = key_override ? options.api_key : model.api_key;
  }
  if (!uses_aws && api_key.empty()) {
    auth_credential = resolve_auth_credential(agent_dir, model.provider);
    if (auth_credential) {
      api_key = auth_credential->key;
    }
  }
  bool bearer_from_env = false;
  if (!uses_aws && api_key.empty()) {
    std::vector<std::string> env_names;
    const std::string provider_env = provider::provider_env_key(model.provider);
    const bool anthropic_api = model.provider == "anthropic" || api == "anthropic-messages";
    if (anthropic_api) {
      // 与 pi 一致：ANTHROPIC_AUTH_TOKEN 走 Bearer，优先于 API key。
      env_names.push_back("ANTHROPIC_AUTH_TOKEN");
    }
    if (!provider_env.empty()) {
      env_names.push_back(provider_env);
    }
    if (anthropic_api) {
      env_names.push_back("ANTHROPIC_OAUTH_TOKEN");
    }
    if (api == "google-generative-ai") {
      // 历史变量名 GOOGLE_API_KEY 与 pi 的 GEMINI_API_KEY 都接受。
      env_names.push_back("GEMINI_API_KEY");
      env_names.push_back("GOOGLE_API_KEY");
    } else if (api == "azure-openai-completions" || api == "azure-openai-responses") {
      env_names.push_back("AZURE_OPENAI_API_KEY");
    }
    if (provider_env.empty()) {
      // 自定义 provider 沿用历史回退顺序。
      env_names.push_back("OPENAI_API_KEY");
      env_names.push_back("DEEPSEEK_API_KEY");
    }
    for (const auto& name : env_names) {
      if (const char* env = std::getenv(name.c_str()); env != nullptr && *env != '\0') {
        api_key = env;
        bearer_from_env = name == "ANTHROPIC_AUTH_TOKEN";
        break;
      }
    }
  }
  if (!uses_aws && api_key.empty()) {
    return fail("缺少 API key（--api-key、models.json、auth.json 或对应环境变量）");
  }

  out.config.base_url = base_override ? options.base_url : model.base_url;
  if (out.config.base_url.empty()) {
    out.config.base_url = api == "anthropic-messages" ? "https://api.anthropic.com"
                          : api == "google-generative-ai"
                              ? "https://generativelanguage.googleapis.com"
                          : api == "openai-responses" ? "https://api.openai.com/v1"
                                                      : "https://api.deepseek.com";
  }
  if (auth_credential && !auth_credential->base_url.empty() && !base_override) {
    out.config.base_url = auth_credential->base_url;
  }
  if (!provider::expand_env_placeholders(out.config.base_url)) {
    return fail("provider " + model.provider + " 的 baseUrl 缺少环境变量: " +
                out.config.base_url);
  }
  // OAuth access token 以 sk-ant-oat 开头（与 pi 的 isOAuthToken 一致）。
  const bool anthropic_oauth_token =
      (model.provider == "anthropic" || api == "anthropic-messages") &&
      api_key.find("sk-ant-oat") != std::string::npos;
  const bool anthropic_oauth_account = auth_credential && auth_credential->oauth &&
                                       model.provider == "anthropic";
  out.config.bearer_auth = model.bearer_auth || bearer_from_env || anthropic_oauth_token ||
                           anthropic_oauth_account;
  out.config.oauth_identity = anthropic_oauth_token || anthropic_oauth_account;
  out.config.headers = model.headers;
  if (auth_credential && auth_credential->oauth &&
      (model.provider == "github-copilot" || model.provider == "copilot")) {
    out.config.bearer_auth = out.config.bearer_auth || api == "anthropic-messages";
    std::vector<std::string> headers = {
        "User-Agent: GitHubCopilotChat/0.35.0",       "Editor-Version: vscode/1.107.0",
        "Editor-Plugin-Version: copilot-chat/0.35.0", "Copilot-Integration-Id: vscode-chat",
        "X-GitHub-Api-Version: 2026-06-01",           "X-Initiator: user",
        "Openai-Intent: conversation-edits",
    };
    headers.insert(headers.end(), model.headers.begin(), model.headers.end());
    out.config.headers = std::move(headers);
  }
  out.config.api_key = std::move(api_key);
  out.config.region = model.region;
  if (uses_aws && out.config.region.empty()) {
    // 目录里的 bedrock baseUrl 形如 https://bedrock-runtime.us-east-1.amazonaws.com。
    constexpr std::string_view marker = "bedrock-runtime.";
    if (const auto start = out.config.base_url.find(marker);
        start != std::string::npos) {
      const auto begin = start + marker.size();
      const auto end = out.config.base_url.find('.', begin);
      if (end != std::string::npos && end > begin) {
        out.config.region =
            out.config.base_url.substr(begin, end - begin);
      }
    }
  }
  out.config.model = model.id;
  out.config.provider = model.provider;
  out.config.max_retries = options.max_retries;
  out.config.supports_reasoning_effort = model.compat.supports_reasoning_effort;
  out.config.max_tokens_field = model.compat.max_tokens_field;
  out.config.requires_reasoning_content = model.compat.requires_reasoning_content;
  out.config.thinking_format = model.compat.thinking_format;
  out.config.supports_store = model.compat.supports_store;
  out.config.supports_developer_role = model.compat.supports_developer_role;
  out.config.supports_usage_in_streaming = model.compat.supports_usage_in_streaming;
  out.config.supports_strict_mode = model.compat.supports_strict_mode;
  out.config.bedrock_reasoning_effort = model.compat.bedrock_reasoning_effort;
  out.config.threads = threads;
  out.config.supports_message_threads =
      api == "anthropic-messages" &&
      (model.compat.supports_message_threads ||
       out.config.base_url.find("api.anthropic.com") != std::string::npos);
  out.config.supports_temperature = model.compat.supports_temperature;
  out.config.force_adaptive_thinking = model.compat.force_adaptive_thinking;
  out.config.sampling_params = model.sampling_params;
  out.config.sampling_params_by_thinking_level = model.sampling_params_by_thinking_level;
  out.config.max_request_bytes = model.max_request_bytes;
  // 会话亲和：同一会话尽量路由到同一后端，提升 prompt cache 命中。
  out.config.session_id = session_id;
  out.config.send_session_affinity_headers = model.compat.send_session_affinity_headers;
  out.config.session_affinity_format = model.compat.session_affinity_format;
  out.config.prompt_cache_key_mode = model.compat.prompt_cache_key_mode;
  out.config.supports_long_cache_retention = model.compat.supports_long_cache_retention;
  return out;
}

// after_provider_response：把状态码与响应头广播给 event 插件。
provider::ResponseCallback make_response_callback(
    const std::shared_ptr<plugin::Manager>& plugins) {
  if (!plugins || !plugins->has_event_subscribers("after_provider_response")) {
    return {};
  }
  return [plugins](long status,
                   const std::vector<std::pair<std::string, std::string>>& headers) {
    provider::Json object = provider::Json::object();
    for (const auto& [name, value] : headers) {
      if (const auto it = object.find(name); it != object.end() && it->is_string()) {
        it.value() = it->get<std::string>() + ", " + value;
      } else {
        object[name] = value;
      }
    }
    plugins->notify("after_provider_response",
                    provider::Json{{"status", status}, {"headers", std::move(object)}});
  };
}

struct ProviderChain {
  std::vector<std::shared_ptr<provider::Provider>> providers;
  std::string api_name;
};

// 组装主 provider + fallback 链；有 fallback 时前置 provider 快速失败，
// 把重试留给最后一个（避免在有备选时长时间等待同一个 429/5xx）。
Result<ProviderChain> build_provider_chain(
    const Options& options, const provider::ModelResolveResult& resolved,
    const std::filesystem::path& agent_dir, const std::shared_ptr<plugin::Manager>& plugins,
    int max_retries, const std::string& session_id,
    const std::shared_ptr<provider::ThreadState>& threads) {
  auto primary = prepare_provider(options, *resolved.model, agent_dir, session_id, threads);
  if (!primary) {
    return fail(primary.error().message);
  }
  std::vector<ProviderBuild> fallbacks;
  fallbacks.reserve(resolved.fallbacks.size());
  for (const auto* fallback : resolved.fallbacks) {
    auto build = prepare_provider(options, *fallback, agent_dir, session_id, threads, false);
    if (!build) {
      continue;
    }
    fallbacks.push_back(std::move(*build));
  }

  primary->config.on_response = make_response_callback(plugins);
  if (!fallbacks.empty()) {
    primary->config.max_retries = 0;
  }
  for (std::size_t i = 0; i < fallbacks.size(); ++i) {
    fallbacks[i].config.on_response = make_response_callback(plugins);
    fallbacks[i].config.max_retries = i + 1 < fallbacks.size() ? 0 : max_retries;
  }

  ProviderChain chain;
  chain.api_name = primary->api_name;
  chain.providers.push_back(provider::make_provider(primary->api, std::move(primary->config)));
  for (auto& build : fallbacks) {
    chain.providers.push_back(provider::make_provider(build.api, std::move(build.config)));
  }
  return chain;
}

} // namespace

std::optional<Runtime> build_runtime(const Options& options, int& exit_code) {
  exit_code = 0;

  Runtime runtime;
  runtime.cwd = options.cwd.empty() ? std::filesystem::current_path()
                                    : std::filesystem::absolute(options.cwd);

  if (options.agent_dir_set && !options.agent_dir.empty()) {
    runtime.agent_dir = std::filesystem::absolute(options.agent_dir);
  } else if (options.compat_pi) {
    runtime.agent_dir = config::pi_agent_dir();
  } else {
    runtime.agent_dir = config::default_agent_dir();
    if (const char* pi_env = std::getenv("PI_CODING_AGENT_DIR");
        pi_env != nullptr && *pi_env != '\0') {
      std::fprintf(stderr,
                   "pith: 默认 agent 目录不使用 PI_CODING_AGENT_DIR（%s）；"
                   "请使用 PITH_AGENT_DIR/--agent-dir，或 --compat-pi/--inherit-pi-resources\n",
                   pi_env);
    }
  }
  runtime.project_dir = runtime.cwd / (options.compat_pi ? ".pi" : ".pith");
  if (!options.compat_pi && !options.agent_dir_set) {
    std::error_code hint_ec;
    const auto pi_home = config::pi_agent_dir();
    if (!pi_home.empty() && std::filesystem::is_directory(pi_home, hint_ec) &&
        !std::filesystem::is_directory(runtime.agent_dir, hint_ec)) {
      std::fprintf(stderr,
                   "pith: 检测到 pi 配置 %s；pith 默认使用 %s。"
                   "可运行 pith migrate --from-pi --apply 迁移，或使用 --compat-pi\n",
                   pi::fs::to_utf8(pi_home).c_str(), pi::fs::to_utf8(runtime.agent_dir).c_str());
    }
  }
  const std::filesystem::path session_dir =
      options.session_dir.empty() ? runtime.agent_dir / "sessions" : options.session_dir;

  std::string create_session_id;
  if (options.no_session || options.resume) {
    runtime.session_path = std::filesystem::temp_directory_path() /
                           ("pith-session-" + session::generate_session_id() + ".jsonl");
    runtime.cleanup_session = true;
  } else if (!options.session_id.empty()) {
    const auto resolved = resolve_session_reference(session_dir, runtime.cwd, options.session_id);
    if (resolved) {
      runtime.session_path = *resolved;
    } else if (resolved.error().message.find("不唯一") != std::string::npos) {
      std::fprintf(stderr, "pith: %s\n", resolved.error().message.c_str());
      exit_code = 1;
      return std::nullopt;
    } else {
      runtime.session_path = new_session_path_for_id(session_dir, runtime.cwd, options.session_id);
      create_session_id = options.session_id;
    }
  } else if (!options.fork_ref.empty()) {
    const auto source = resolve_session_reference(session_dir, runtime.cwd, options.fork_ref);
    if (!source) {
      std::fprintf(stderr, "pith: %s\n", source.error().message.c_str());
      exit_code = 1;
      return std::nullopt;
    }
    runtime.session_path = new_session_path(session_dir, runtime.cwd);
    try {
      fork_session(*source, runtime.session_path, runtime.cwd);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "pith: fork 失败: %s\n", e.what());
      exit_code = 1;
      return std::nullopt;
    }
  } else if (!options.session_path.empty()) {
    const auto direct = options.session_path.is_absolute() ? options.session_path
                                                           : runtime.cwd / options.session_path;
    if (std::filesystem::exists(direct)) {
      runtime.session_path = direct;
    } else {
      const auto resolved =
          resolve_session_reference(session_dir, runtime.cwd, pi::fs::to_utf8(options.session_path));
      if (!resolved) {
        std::fprintf(stderr, "pith: %s\n", resolved.error().message.c_str());
        exit_code = 1;
        return std::nullopt;
      }
      runtime.session_path = *resolved;
    }
  } else if (options.continue_latest) {
    const auto latest = latest_session(session_dir, runtime.cwd);
    if (!latest) {
      std::fprintf(stderr, "pith: 当前目录没有可继续的会话\n");
      exit_code = 1;
      return std::nullopt;
    }
    runtime.session_path = *latest;
  } else {
    runtime.session_path = new_session_path(session_dir, runtime.cwd);
  }

  try {
    if (std::filesystem::exists(runtime.session_path)) {
      runtime.session =
          std::make_unique<session::Session>(session::Session::load(runtime.session_path));
    } else {
      runtime.session = std::make_unique<session::Session>(
          session::Session::create(runtime.session_path, pi::fs::to_utf8(runtime.cwd), create_session_id));
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "pith: 打开会话失败: %s\n", e.what());
    exit_code = 1;
    return std::nullopt;
  }

  // 与 pi 一致：resume/打开旧会话时采用 header 里的 cwd，而不是当前目录。
  // 目录已被移动/删除时退回当前目录，避免工具路径全部失效。
  if (const std::string session_cwd = runtime.session->header().cwd; !session_cwd.empty()) {
    const std::filesystem::path session_cwd_path = pi::fs::from_utf8(session_cwd);
    if (session_cwd_path != runtime.cwd) {
      std::error_code cwd_ec;
      if (std::filesystem::is_directory(session_cwd_path, cwd_ec)) {
        runtime.cwd = session_cwd_path;
        runtime.project_dir = runtime.cwd / (options.compat_pi ? ".pi" : ".pith");
        const std::string cwd_text = pi::fs::to_utf8(runtime.cwd);
        std::fprintf(stderr, "pith: 已切换到会话目录 %s\n", cwd_text.c_str());
      } else {
        const std::string cwd_text = pi::fs::to_utf8(runtime.cwd);
        std::fprintf(stderr, "pith: 会话目录不存在（%s），继续使用当前目录 %s\n",
                     session_cwd.c_str(), cwd_text.c_str());
      }
    }
  }

  if (options.session_name_set && runtime.session->session_name() != options.session_name) {
    try {
      runtime.session->append_session_info(options.session_name);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "pith: 设置会话名失败: %s\n", e.what());
      exit_code = 1;
      return std::nullopt;
    }
  }

  runtime.options = options;
  runtime.settings = context::load_settings(runtime.agent_dir);
  runtime.inherit_pi_resources =
      options.inherit_pi_resources_set
          ? options.inherit_pi_resources
          : (runtime.settings.loaded ? runtime.settings.inherit_pi_resources : false);
  if (runtime.inherit_pi_resources) {
    runtime.inherit_agent_dir = config::pi_agent_dir();
    runtime.inherit_project_dir = runtime.cwd / ".pi";
  }
  runtime.project_has_local_resources = context::project_has_local_resources(
      runtime.cwd, runtime.project_dir, runtime.inherit_project_dir);
  runtime.project_trust_explicit = options.project_trust_set;
  if (options.project_trust_set) {
    runtime.project_trusted = options.project_trusted;
  } else {
    const auto decision = context::get_project_trust(runtime.agent_dir, runtime.cwd);
    if (decision == context::TrustDecision::Trusted) {
      runtime.project_trusted = true;
      runtime.project_trust_known = true;
    } else if (decision == context::TrustDecision::Untrusted) {
      runtime.project_trusted = false;
      runtime.project_trust_known = true;
    } else {
      runtime.project_trusted = !runtime.project_has_local_resources;
    }
  }
  if (!runtime.project_trusted && runtime.project_has_local_resources) {
    std::fprintf(stderr, "pith: 项目本地资源未信任，已跳过；使用 --approve 或 TUI /trust 后重启\n");
  }

  std::vector<std::string> warnings;
  runtime.registry = provider::ModelRegistry::load(runtime.agent_dir, runtime.project_dir,
                                                   runtime.model_diagnostics,
                                                   runtime.project_trusted);
  for (const auto& diagnostic : runtime.model_diagnostics) {
    std::fprintf(stderr, "pith: %s\n", provider::format_model_diagnostic(diagnostic).c_str());
  }

  // 沙箱模式要在加载插件前确定：workspace 下进程内 native 插件默认跳过。
  std::string sandbox_mode = options.sandbox;
  if (!options.sandbox_set && !runtime.settings.sandbox.empty()) {
    sandbox_mode = runtime.settings.sandbox;
  }
  const bool workspace_sandbox = sandbox_mode == "workspace";

  const std::vector<std::string> cycle_patterns =
      options.models.empty() ? runtime.settings.models : options.models;
  if (cycle_patterns.empty()) {
    // 与 pi 一致：未配置 models 时只循环“可用”模型，避免 Ctrl+P 在
    // 上千个目录模型里打转。可用 = 有凭据（env/auth.json/自定义 apiKey）
    // 或本地 provider。
    const std::vector<std::string> auth_providers = auth::list_auth_providers(runtime.agent_dir);
    const std::unordered_set<std::string> authed(auth_providers.begin(), auth_providers.end());
    for (const auto& model : runtime.registry.all()) {
      bool available = !model.api_key.empty() || authed.contains(model.provider) ||
                       model.provider == "ollama" || model.provider == "lmstudio";
      if (!available) {
        const std::string env_key = provider::provider_env_key(model.provider);
        if (!env_key.empty()) {
          const char* env = std::getenv(env_key.c_str());
          available = env != nullptr && *env != '\0';
        }
      }
      if (available) {
        runtime.model_cycle.push_back(&model);
      }
    }
    if (runtime.model_cycle.empty()) {
      runtime.model_cycle = runtime.registry.match_patterns({});
    }
  } else {
    runtime.model_cycle = runtime.registry.match_patterns(cycle_patterns);
    if (runtime.model_cycle.empty()) {
      std::fprintf(stderr, "pith: 警告: models 没有匹配到任何模型，Ctrl+P 将使用全部模型\n");
      runtime.model_cycle = runtime.registry.match_patterns({});
    }
  }

  std::string model_pattern = options.model;
  std::string provider_filter = options.provider;
  bool restored_model = false;
  if (!options.model_set && !options.provider_set && runtime.settings.loaded) {
    if (!runtime.settings.default_model.empty()) {
      model_pattern = runtime.settings.default_model;
      provider_filter = runtime.settings.default_provider;
    } else if (!runtime.settings.default_provider.empty()) {
      provider_filter = runtime.settings.default_provider;
    }
  }
  if (!options.model_set && !options.provider_set) {
    if (const auto saved = last_model_change(*runtime.session)) {
      model_pattern = saved->first + "/" + saved->second;
      provider_filter.clear();
      restored_model = true;
    }
  }

  provider::ModelResolveResult resolved;
  if (!provider_filter.empty() && !options.model_set) {
    for (const auto* candidate : runtime.registry.search(provider_filter)) {
      if (candidate->provider == provider_filter) {
        resolved.model = candidate;
        break;
      }
    }
  } else {
    resolved = runtime.registry.resolve(model_pattern, provider_filter);
  }

  if (resolved.model == nullptr && restored_model) {
    std::fprintf(stderr, "pith: 警告: 会话模型 %s 不可用，使用默认模型\n", model_pattern.c_str());
    model_pattern = options.model;
    provider_filter = options.provider;
    resolved = runtime.registry.resolve(model_pattern, provider_filter);
  }

  if (resolved.model == nullptr) {
    std::fprintf(stderr, "pith: 未知模型: %s\n",
                 provider_filter.empty() ? model_pattern.c_str()
                                         : (provider_filter + "/" + model_pattern).c_str());
    exit_code = 2;
    return std::nullopt;
  }
  runtime.model = *resolved.model;
  // Ctrl+P 的循环列表始终包含当前模型（例如 --api-key 覆盖或远程会话恢复时）。
  const bool cycle_has_model =
      std::any_of(runtime.model_cycle.begin(), runtime.model_cycle.end(),
                  [&](const provider::ModelInfo* item) {
                    return item->provider == runtime.model.provider &&
                           item->id == runtime.model.id;
                  });
  if (!cycle_has_model) {
    runtime.model_cycle.push_back(&runtime.model);
  }

  // 插件先启动：provider 的响应回调需要拿到 event 插件集合。
  std::vector<std::filesystem::path> plugin_paths;
  plugin_paths.reserve(options.plugin_paths.size());
  for (const auto& path : options.plugin_paths) {
    plugin_paths.emplace_back(path);
  }
  runtime.plugins = plugin::Manager::start(runtime.agent_dir, runtime.project_dir,
                                          runtime.project_trusted, plugin_paths,
                                          options.load_plugins, warnings, runtime.cwd,
                                          options.allow_unsigned_plugins,
                                          !workspace_sandbox ||
                                              options.allow_unsandboxed_native_plugins);
  const bool plugin_debug =
      options.plugin_debug ||
      (std::getenv("PITH_PLUGIN_DEBUG") != nullptr && *std::getenv("PITH_PLUGIN_DEBUG") != '\0');
  runtime.plugin_hook_sink = std::make_shared<PluginHookSink>();
  const auto hook_sink = runtime.plugin_hook_sink;
  runtime.plugins->set_hook_observer([hook_sink, plugin_debug](
                                         const plugin::PluginHookRecord& record) {
    if (plugin_debug) {
      std::string fields;
      for (const auto& field : record.fields) {
        if (!fields.empty()) {
          fields += ",";
        }
        fields += field;
      }
      std::string detail = record.detail;
      for (char& ch : detail) {
        if (ch == '\n' || ch == '\r') {
          ch = ' ';
        }
      }
      if (detail.size() > 120) {
        detail.resize(120);
        detail += "...";
      }
      std::fprintf(stderr, "pith: plugin %s: %s %s%s%.1fms%s%s\n", record.plugin.c_str(),
                   record.hook.c_str(), record.action.c_str(),
                   fields.empty() ? "" : (" [" + fields + "]").c_str(),
                   static_cast<double>(record.duration_us) / 1000.0,
                   detail.empty() ? "" : "  ", detail.c_str());
    }
    std::function<void(const provider::Json&)> callback;
    {
      std::lock_guard lock(hook_sink->mutex);
      callback = hook_sink->callback;
    }
    if (callback) {
      callback(plugin::hook_record_json(record));
    }
  });

  runtime.thread_state = std::make_shared<provider::ThreadState>();
  auto provider_chain =
      build_provider_chain(options, resolved, runtime.agent_dir, runtime.plugins,
                           options.max_retries, runtime.session->header().id,
                           runtime.thread_state);
  if (!provider_chain) {
    std::fprintf(stderr, "pith: %s\n", provider_chain.error().message.c_str());
    exit_code = 2;
    return std::nullopt;
  }
  runtime.api = provider_chain->api_name;
  runtime.provider =
      std::make_shared<provider::RelayProvider>(provider_chain->providers.front());
  runtime.provider->set_fallback_callback(
      [](std::size_t index, const std::string& reason) {
        std::fprintf(stderr, "pith: provider 失败（%s），切换到 fallback #%zu\n", reason.c_str(),
                     index);
      });
  runtime.provider->set_chain(std::move(provider_chain->providers));

  runtime.resources = context::load_resources(
      runtime.agent_dir, runtime.project_dir, options.skill_paths, options.prompt_template_paths,
      options.load_skills, options.load_prompt_templates, runtime.project_trusted);
  if (runtime.inherit_pi_resources && !runtime.inherit_agent_dir.empty()) {
    const context::Resources inherited = context::load_resources(
        runtime.inherit_agent_dir, runtime.inherit_project_dir, {}, {}, options.load_skills,
        options.load_prompt_templates, runtime.project_trusted);
    context::merge_resources(runtime.resources, inherited);
  }
  if (options.load_skills) {
    // Agent Skills 规范位置（~/.agents/skills 与项目祖先 .agents/skills）优先级
    // 低于 pith 的 agent_dir/skills、项目 .pith/skills 与显式 --skill。
    context::Resources agent_skills;
    context::load_agent_skills(agent_skills, runtime.cwd, runtime.project_trusted);
    context::merge_resources(runtime.resources, agent_skills);
  }
  for (const auto& warning : runtime.resources.warnings) {
    std::fprintf(stderr, "pith: %s\n", warning.c_str());
  }

  runtime.tools = std::make_unique<agent::ToolRegistry>();
  tool::register_builtin_tools(*runtime.tools);

  runtime.mcp = mcp::Manager::start(runtime.agent_dir, runtime.project_dir, options.mcp_enabled,
                                    warnings, runtime.project_trusted);
  for (const auto& tool : runtime.mcp->tools()) {
    runtime.tools->add(tool);
    if (!options.defer_mcp_tools) {
      runtime.tools->activate(tool->name());
    }
  }
  for (const auto& info : runtime.mcp->prompts()) {
    context::McpPrompt prompt;
    prompt.server = info.server;
    prompt.name = info.name;
    prompt.command = info.command;
    prompt.description = info.description;
    for (const auto& argument : info.arguments) {
      prompt.arguments.push_back(
          context::McpPromptArgument{argument.name, argument.description, argument.required});
    }
    runtime.resources.mcp_prompts.push_back(std::move(prompt));
  }
  if (!runtime.resources.mcp_prompts.empty()) {
    const std::shared_ptr<mcp::Manager> manager = runtime.mcp;
    runtime.resources.expand_mcp_prompt =
        [manager](const context::McpPrompt& prompt,
                  const std::vector<std::pair<std::string, std::string>>& arguments)
            -> Result<std::string> {
          provider::Json object = provider::Json::object();
          for (const auto& [name, value] : arguments) {
            object[name] = value;
          }
          return manager->get_prompt(prompt.server, prompt.name, object);
        };
  }
  for (const auto& warning : warnings) {
    std::fprintf(stderr, "pith: %s\n", warning.c_str());
  }
  warnings.clear();

  std::vector<std::string> extension_paths = runtime.settings.extensions;
  extension_paths.insert(extension_paths.end(), options.extension_paths.begin(),
                         options.extension_paths.end());
  const extension::Set extension_set =
      extension::load(runtime.agent_dir, runtime.cwd, runtime.project_dir, runtime.project_trusted,
                      extension_paths, options.load_extensions);
  for (const auto& warning : extension_set.warnings) {
    std::fprintf(stderr, "pith: %s\n", warning.c_str());
  }
  for (const auto& spec : extension_set.tools) {
    try {
      runtime.tools->add(extension::make_tool(spec));
    } catch (const std::exception& e) {
      std::fprintf(stderr, "pith: 扩展工具 %s 注册失败: %s\n", spec.name.c_str(), e.what());
    }
  }
  for (const auto& command : extension_set.commands) {
    context::PromptTemplate tmpl;
    tmpl.name = command.name;
    tmpl.description = command.description;
    tmpl.body = command.body;
    runtime.resources.templates.push_back(std::move(tmpl));
  }

  for (const auto& tool : runtime.plugins->tools()) {
    try {
      runtime.tools->add(tool);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "pith: 插件工具 %s 注册失败: %s\n", std::string{tool->name()}.c_str(),
                   e.what());
    }
  }
  // 插件告警延后到工具注册后输出。
  for (const auto& warning : warnings) {
    std::fprintf(stderr, "pith: %s\n", warning.c_str());
  }

  // 恢复上次会话中已激活的 deferred 工具（system.toolsAdded）。
  for (const auto& name : context::session_tool_names(*runtime.session)) {
    runtime.tools->activate(name);
  }

  // 所有工具注册完成后再决定是否需要 tool_search。
  if (runtime.tools->has_deferred() && runtime.tools->find("tool_search") == nullptr) {
    runtime.tools->add(tool::make_tool_search(*runtime.tools));
  }

  const ToolFilter tool_filter{options.no_tools, options.no_builtin_tools, options.tool_allow,
                               options.tool_exclude};
  runtime.tools->retain([&](const agent::Tool& tool) { return tool_filter.allowed(tool.name()); });
  // 显式 --tools mcp__x 直接激活，避免“选了但还要再搜索”。
  for (const agent::Tool* tool : runtime.tools->all_tools()) {
    if (tool_filter.explicitly_allowed(tool->name())) {
      runtime.tools->activate(tool->name());
    }
  }
  if (runtime.tools->has_deferred() && runtime.tools->find("tool_search") == nullptr) {
    std::fprintf(stderr,
                 "pith: 警告: 仍有未加载的延迟工具，但 tool_search 被过滤；"
                 "请用 --tools 显式选择或移除对应过滤\n");
  }
  if (runtime.tools->size() == 0 &&
      (!options.tool_allow.empty() || options.no_tools || options.no_builtin_tools)) {
    std::fprintf(stderr, "pith: 警告: 当前没有可用工具\n");
  }

  // 插件资源发现必须早于 system prompt 构建，否则新 skills 不会进入 prompt。
  if (runtime.plugins) {
    runtime.plugins->notify(
        "session_start", provider::Json{{"session", pi::fs::to_utf8(runtime.session_path)},
                                        {"cwd", pi::fs::to_utf8(runtime.cwd)}});
    if (runtime.plugins->has_event_subscribers("resources_discover")) {
      const provider::Json discovered = runtime.plugins->discover_resources(
          provider::Json{{"cwd", pi::fs::to_utf8(runtime.cwd)}, {"reason", "startup"}});
      const auto collect = [](const provider::Json& value, std::vector<std::string>& out) {
        if (!value.is_array()) {
          return;
        }
        for (const auto& item : value) {
          if (item.is_string()) {
            out.push_back(item.get<std::string>());
          }
        }
      };
      std::vector<std::string> skill_paths;
      std::vector<std::string> prompt_paths;
      collect(discovered.value("skillPaths", provider::Json::array()), skill_paths);
      collect(discovered.value("promptPaths", provider::Json::array()), prompt_paths);
      collect(discovered.value("themePaths", provider::Json::array()), runtime.theme_paths);
      if (!skill_paths.empty() || !prompt_paths.empty()) {
        const context::Resources extra =
            context::load_resources({}, {}, skill_paths, prompt_paths, true, true, false);
        for (const auto& warning : extra.warnings) {
          std::fprintf(stderr, "pith: %s\n", warning.c_str());
        }
        context::merge_resources(runtime.resources, extra);
      }
    }
  }

  const std::vector<provider::ToolSpec> tool_specs = runtime.tools->specs();

  context::PromptOptions prompt_options;
  prompt_options.cwd = runtime.cwd;
  prompt_options.agent_dir = runtime.agent_dir;
  prompt_options.custom_prompt = options.system_prompt;
  prompt_options.append_system = options.system;
  prompt_options.load_context_files = options.load_context_files;
  // AGENTS.md/CLAUDE.md 是项目指令，不属于 .pith 资源，不能被 project trust 门控。
  prompt_options.load_project_context = true;
  prompt_options.tools = context::tool_infos(tool_specs);
  for (const auto& skill : runtime.resources.skills) {
    prompt_options.skills.push_back(
        context::SkillPromptInfo{skill.name, skill.description, pi::fs::to_utf8(skill.file_path)});
  }

  const context::Prompt prompt = context::build_prompt(prompt_options);
  runtime.prompt = prompt;
  runtime.tool_specs = tool_specs;
  runtime.context_files.reserve(prompt.context_files.size());
  for (const auto& file : prompt.context_files) {
    runtime.context_files.push_back(file.path);
  }

  std::string level = options.thinking_level;
  bool thinking_enabled = options.thinking;
  if (!options.thinking_set && runtime.settings.loaded &&
      !runtime.settings.default_thinking_level.empty()) {
    level = runtime.settings.default_thinking_level;
    thinking_enabled = level != "off";
  }
  if (!options.thinking_set && resolved.thinking_level.empty()) {
    if (const auto saved = last_thinking_level(*runtime.session)) {
      level = *saved;
      thinking_enabled = level != "off";
    }
  }
  if (!resolved.thinking_level.empty()) {
    level = resolved.thinking_level;
    thinking_enabled = level != "off";
  }
  const provider::ThinkingSelection thinking =
      provider::resolve_thinking(runtime.model, level, thinking_enabled);

  context::ensure_selection(*runtime.session, runtime.model.provider, runtime.model.id,
                            thinking.level);
  context::ensure_system_prompt(*runtime.session, prompt, tool_specs);

  agent::AgentOptions agent_options;
  agent_options.system = prompt.render();
  agent_options.thinking = thinking.thinking;
  agent_options.model_reasoning = runtime.model.reasoning;
  agent_options.effort = thinking.effort;
  agent_options.thinking_level = thinking.level;
  // 请求级输出上限：Anthropic 必填，其他协议用于约束生成长度。
  agent_options.max_tokens = runtime.model.max_tokens > 0 ? runtime.model.max_tokens : 16'384;
  agent_options.max_turns = options.max_turns;
  // provider 内部已重试 max_retries 次；agent 级预算据此扣减。
  agent_options.provider_retry_max = std::max(0, options.max_retries);
  agent_options.on_tools_changed = [session = runtime.session.get(),
                                    tools = runtime.tools.get(), prompt = runtime.prompt]() {
    context::ensure_system_prompt(*session, prompt, tools->specs());
  };
  std::string tool_execution = options.tool_execution;
  if (!options.tool_execution_set && runtime.settings.loaded &&
      !runtime.settings.tool_execution.empty()) {
    tool_execution = runtime.settings.tool_execution;
  }
  agent_options.tool_execution = tool_execution == "sequential"
                                     ? agent::ToolExecutionMode::Sequential
                                     : agent::ToolExecutionMode::Parallel;
  agent_options.cwd = runtime.cwd;
  agent_options.supports_images = runtime.model.image_input;
  agent_options.image_resize = runtime.model.image_resize;
  agent_options.provider = runtime.model.provider;
  agent_options.model = runtime.model.id;
  agent_options.cost_rates =
      provider::CostRates{runtime.model.cost_input, runtime.model.cost_output,
                          runtime.model.cost_cache_read, runtime.model.cost_cache_write,
                          runtime.model.cost_tiers};
  const CacheResolution cache = resolve_cache(options, runtime.settings, runtime.model);
  agent_options.cache_retention = cache.retention;
  agent_options.cache_ttl_ms = cache.ttl_ms;
  const std::string warming_mode = cache_warming_mode(options, runtime.settings);
  agent_options.cache_warming.enabled =
      cache.retention != provider::CacheRetention::None && warming_mode != "off";
  agent_options.cache_warming.streaming = warming_mode == "streaming";
  agent_options.compaction.enabled = options.auto_compaction;
  agent_options.compaction.context_window =
      options.context_window_set ? options.context_window : runtime.model.context_window;
  agent_options.compaction.reserve_tokens = options.reserve_tokens;
  agent_options.compaction.keep_recent_tokens = options.keep_recent_tokens;
  agent_options.compaction.cost_rates = agent_options.cost_rates;

  agent::PermissionMode permission_mode = agent::PermissionMode::Allow;
  std::string permission_text = options.permission_mode;
  if (!options.permission_mode_set && !runtime.settings.permission_mode.empty()) {
    permission_text = runtime.settings.permission_mode;
  }
  if (!permission_text.empty()) {
    (void)agent::parse_permission_mode(permission_text, permission_mode);
  }
  agent_options.permission.default_mode = permission_mode;

  if (workspace_sandbox) {
    std::error_code sandbox_ec;
    const auto sandbox_root = std::filesystem::weakly_canonical(runtime.cwd, sandbox_ec);
    agent_options.sandbox.workspace_only = true;
    agent_options.sandbox.root = sandbox_ec ? runtime.cwd : sandbox_root;
  }
  for (const auto& [pattern, mode_text] : runtime.settings.permission_tools) {
    agent::PermissionMode rule_mode = agent::PermissionMode::Allow;
    if (agent::parse_permission_mode(mode_text, rule_mode)) {
      agent_options.permission.rules.push_back(agent::PermissionRule{pattern, rule_mode});
    }
  }
  auto extension_before =
      extension::make_before_hook(extension_set.hooks, runtime.cwd, agent_options.sandbox);
  auto extension_after =
      extension::make_after_hook(extension_set.hooks, runtime.cwd, agent_options.sandbox);
  // 流事件聚合：100ms / 1024 字符，stop/error 立即透传。
  std::shared_ptr<provider::StreamEventBatcher> stream_batcher;
  if (runtime.plugins &&
      runtime.plugins->has_event_subscribers("provider_stream_event")) {
    const std::shared_ptr<plugin::Manager> plugins = runtime.plugins;
    stream_batcher = std::make_shared<provider::StreamEventBatcher>(
        [plugins](const provider::ProviderStreamInfo& info,
                  const provider::StreamEvent& event) {
          plugins->notify("provider_stream_event",
                          provider::stream_event_to_json(info, event));
        });
  }
  if (runtime.plugins) {
    const std::shared_ptr<plugin::Manager> plugins = runtime.plugins;
    agent_options.before_tool =
        [plugins, extension_before](const std::string& tool_name, const provider::Json& arguments)
        -> std::optional<std::string> {
      plugins->notify("tool_call",
                      provider::Json{{"tool", tool_name}, {"arguments", arguments}});
      if (extension_before) {
        return extension_before(tool_name, arguments);
      }
      return std::nullopt;
    };
    agent_options.after_tool = [plugins, extension_after](const std::string& tool_name,
                                                          const provider::Json& arguments,
                                                          const agent::ToolResult& result) {
      plugins->notify("tool_result",
                      provider::Json{{"tool", tool_name},
                                     {"arguments", arguments},
                                     {"text", result.text},
                                     {"isError", result.is_error}});
      if (extension_after) {
        extension_after(tool_name, arguments, result);
      }
    };
    agent_options.intercept_tool =
        [plugins](const std::string& tool_name,
                  provider::Json& arguments) -> std::optional<std::string> {
      auto result = plugins->intercept_tool(tool_name, arguments);
      if (!result) {
        return result.error().message;
      }
      arguments = std::move(*result);
      return std::nullopt;
    };
    agent_options.on_event = [plugins, stream_batcher](const agent::AgentEvent& event) {
      if (stream_batcher && event.kind == agent::AgentEvent::Kind::AgentEnd) {
        stream_batcher->flush();
      }
      const char* name = agent_event_name(event.kind);
      if (name == nullptr) {
        return;
      }
      provider::Json payload = provider::Json::object();
      payload["turn"] = event.turn;
      if (!event.reason.empty()) {
        payload["reason"] = event.reason;
      }
      if (!event.error.empty()) {
        payload["error"] = event.error;
      }
      if (!event.tool_call_id.empty()) {
        payload["toolCallId"] = event.tool_call_id;
        payload["toolName"] = event.tool_name;
      }
      if (!event.tool_arguments.empty()) {
        payload["arguments"] = event.tool_arguments;
        payload["args"] = event.tool_arguments;
      }
      if (event.kind == agent::AgentEvent::Kind::ToolUpdate && !event.text.empty()) {
        payload["partialResult"] = event.text;
      }
      if (event.kind == agent::AgentEvent::Kind::MessageDelta) {
        const provider::Json delta = agent::agent_event_to_json(event);
        payload["assistantMessageEvent"] =
            delta.value("assistantMessageEvent", provider::Json::object());
        if (delta.contains("delta")) {
          payload["delta"] = delta["delta"];
        }
        payload["channel"] = event.channel;
        payload["phase"] = event.phase;
      }
      if (!event.tool_message.empty()) {
        payload["message"] = event.tool_message;
      }
      if (!event.message.empty()) {
        payload["message"] = event.message;
      }
      if (!event.tool_results.empty()) {
        payload["toolResults"] = event.tool_results;
      }
      if (!event.messages.empty()) {
        payload["messages"] = event.messages;
      }
      if (!event.text.empty()) {
        payload["text"] = event.text;
      }
      plugins->notify(name, payload);
      if (event.kind == agent::AgentEvent::Kind::AgentEnd) {
        plugins->notify("agent_settled",
                        provider::Json{{"aborted", event.reason == "aborted"}});
      }
      if (event.kind == agent::AgentEvent::Kind::CompactionEnd) {
        if (event.error.empty() && !event.aborted) {
          plugins->notify("session_compact",
                          provider::Json{{"reason", event.reason},
                                         {"summary", event.summary},
                                         {"tokensBefore", event.tokens_before},
                                         {"tokensAfter", event.tokens_after},
                                         {"usage", event.usage}});
        } else {
          plugins->notify("session_compact_failed",
                          provider::Json{{"reason", event.reason},
                                         {"error", event.error},
                                         {"aborted", event.aborted}});
        }
      }
    };
  } else {
    agent_options.before_tool = std::move(extension_before);
    agent_options.after_tool = std::move(extension_after);
  }
  runtime.agent_options = std::move(agent_options);
  if (runtime.plugins) {
    auto plugins = runtime.plugins;
    if (plugins->has_event_subscribers("context")) {
      runtime.agent_options.context_hook = [plugins](std::vector<provider::Json>& messages) {
        provider::Json input = provider::Json::array();
        for (const auto& message : messages) {
          if (message.value("role", "") != "system") {
            input.push_back(message);
          }
        }
        provider::Json updated = plugins->intercept_context(input);
        if (!updated.is_array() || updated == input) {
          return;
        }
        messages.clear();
        for (auto& message : updated) {
          messages.push_back(std::move(message));
        }
      };
    }
    if (plugins->has_event_subscribers("before_provider_headers")) {
      runtime.agent_options.before_provider_headers =
          [plugins](std::vector<std::string>& headers) {
            provider::Json map = provider::Json::object();
            for (const auto& header : headers) {
              const auto colon = header.find(':');
              if (colon == std::string::npos) {
                continue;
              }
              std::string name = header.substr(0, colon);
              std::string value = header.substr(colon + 1);
              while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
                value.erase(value.begin());
              }
              map[name] = value;
            }
            const plugin::SessionEventResult result =
                plugins->intercept_session_event("before_provider_headers",
                                                 provider::Json{{"headers", map}});
            if (!result.allow) {
              return;
            }
            const auto updated = result.payload.find("headers");
            if (updated == result.payload.end() || !updated->is_object()) {
              return;
            }
            headers.clear();
            for (const auto& [name, value] : updated->items()) {
              if (value.is_string()) {
                headers.push_back(name + ": " + value.get<std::string>());
              }
            }
          };
    }
    if (plugins->has_event_subscribers("before_provider_request") ||
        plugins->has_event_subscribers("context_with_system")) {
      runtime.agent_options.before_provider_request =
          [plugins](provider::ChatRequest& request) {
            if (plugins->has_event_subscribers("context_with_system")) {
              plugins->notify(
                  "context_with_system",
                  provider::Json{{"system", request.system},
                                 {"messages", provider::Json(request.messages)}});
            }
            if (!plugins->has_event_subscribers("before_provider_request")) {
              return;
            }
            const provider::Json payload = provider::chat_request_to_json(request);
            const provider::Json updated = plugins->intercept_provider_request(payload);
            provider::apply_chat_request_json(updated, request);
          };
    }
    if (plugins->has_event_subscribers("input")) {
      runtime.agent_options.input =
          [plugins](const std::string& text) -> std::optional<std::string> {
        const provider::Json payload{{"text", text}, {"source", "user"}};
        const plugin::SessionEventResult result =
            plugins->intercept_session_event("input", payload);
        if (!result.allow) {
          return std::nullopt;
        }
        const auto it = result.payload.find("text");
        if (it != result.payload.end() && it->is_string()) {
          return it->get<std::string>();
        }
        return text;
      };
    }
    if (plugins->has_event_subscribers("before_agent_start")) {
      const std::string system_prompt = runtime.agent_options.system;
      runtime.agent_options.before_agent_start =
          [plugins, system_prompt](const std::string& user_text) -> std::optional<std::string> {
        provider::Json payload{{"prompt", user_text},
                               {"systemPrompt", system_prompt},
                               {"messageType", "user"}};
        const plugin::SessionEventResult result =
            plugins->intercept_session_event("before_agent_start", payload);
        if (!result.allow) {
          return std::nullopt;
        }
        const auto it = result.payload.find("prompt");
        if (it != result.payload.end() && it->is_string()) {
          return it->get<std::string>();
        }
        return user_text;
      };
    }
    if (stream_batcher) {
      runtime.agent_options.on_provider_stream_event =
          [stream_batcher](const provider::ProviderStreamInfo& info,
                           const provider::StreamEvent& event) {
            stream_batcher->push(info, event);
          };
    }
  }
  return runtime;
}

Runtime::~Runtime() {
  if (plugins) {
    const auto dropped = plugins->dropped_events();
    if (dropped > 0) {
      std::fprintf(stderr, "pith: 插件事件丢弃 %llu 条（慢插件或流事件预算）\n",
                   static_cast<unsigned long long>(dropped));
    }
    plugins->notify("session_shutdown", provider::Json{{"session", pi::fs::to_utf8(session_path)},
                                                       {"cwd", pi::fs::to_utf8(cwd)}});
  }
  if (cleanup_session) {
    session.reset();
    std::error_code ec;
    std::filesystem::remove(session_path, ec);
  }
}

void Runtime::set_plugin_hook_observer(
    std::function<void(const provider::Json&)> observer) {
  if (!plugin_hook_sink) {
    return;
  }
  std::lock_guard lock(plugin_hook_sink->mutex);
  plugin_hook_sink->callback = std::move(observer);
}

provider::Json Runtime::plugin_status() const {
  std::vector<std::string> warnings;
  const auto discovery = plugin::discover_plugins(agent_dir, project_dir, project_trusted, {},
                                                  options.load_plugins);
  const auto trust =
      plugin::TrustStore::load(agent_dir, project_dir, project_trusted, warnings);
  std::vector<plugin::PluginHookRecord> hooks;
  std::uint64_t dropped = 0;
  if (plugins) {
    hooks = plugins->recent_hooks();
    dropped = plugins->dropped_events();
  }
  return plugin::plugin_status_json(discovery, trust, hooks, dropped);
}

Result<provider::ModelInfo> Runtime::switch_model(const std::string& pattern,
                                                  const std::string& provider_filter,
                                                  agent::AgentOptions& loop_options,
                                                  const std::string& source) {
  const provider::ModelResolveResult resolved = registry.resolve(pattern, provider_filter);
  if (resolved.model == nullptr) {
    return fail("未知模型: " + pattern);
  }
  const provider::ModelInfo previous = model;

  auto provider_chain = build_provider_chain(options, resolved, agent_dir, plugins,
                                             options.max_retries, session->header().id,
                                             thread_state);
  if (!provider_chain) {
    return fail(provider_chain.error().message);
  }
  provider->set_chain(std::move(provider_chain->providers));
  model = *resolved.model;
  api = provider_chain->api_name;

  const std::string previous_level =
      loop_options.thinking ? loop_options.thinking_level : "off";
  std::string level = previous_level;
  bool thinking_enabled = loop_options.thinking;
  if (!resolved.thinking_level.empty()) {
    level = resolved.thinking_level;
    thinking_enabled = level != "off";
  }
  const provider::ThinkingSelection thinking =
      provider::resolve_thinking(model, level, thinking_enabled);

  loop_options.thinking = thinking.thinking;
  loop_options.model_reasoning = model.reasoning;
  loop_options.effort = thinking.effort;
  loop_options.thinking_level = thinking.level;
  loop_options.supports_images = model.image_input;
  loop_options.image_resize = model.image_resize;
  loop_options.provider = model.provider;
  loop_options.model = model.id;
  loop_options.max_tokens = model.max_tokens > 0 ? model.max_tokens : 16'384;
  loop_options.cost_rates =
      provider::CostRates{model.cost_input, model.cost_output, model.cost_cache_read,
                          model.cost_cache_write, model.cost_tiers};
  loop_options.compaction.cost_rates = loop_options.cost_rates;
  const CacheResolution cache = resolve_cache(options, settings, model);
  loop_options.cache_retention = cache.retention;
  loop_options.cache_ttl_ms = cache.ttl_ms;
  const std::string warming_mode = cache_warming_mode(options, settings);
  loop_options.cache_warming.enabled =
      cache.retention != provider::CacheRetention::None && warming_mode != "off";
  loop_options.cache_warming.streaming = warming_mode == "streaming";
  loop_options.compaction.context_window =
      options.context_window_set ? options.context_window : model.context_window;

  context::ensure_selection(*session, model.provider, model.id, thinking.level);

  if (plugins) {
    provider::Json payload =
        provider::Json{{"model", model_select_json(model)}, {"source", source}};
    if (!previous.id.empty()) {
      payload["previousModel"] = model_select_json(previous);
    }
    plugins->notify("model_select", payload);
    if (thinking.level != previous_level) {
      plugins->notify("thinking_level_select",
                      provider::Json{{"level", thinking.level},
                                     {"previousLevel", previous_level}});
    }
  }

  return model;
}

} // namespace pi::runtime
