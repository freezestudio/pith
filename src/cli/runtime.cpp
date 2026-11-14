#include "cli/runtime.hpp"

#include "cli/paths.hpp"
#include "context/prompt.hpp"
#include "context/transcript.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace pi::cli {

std::optional<Runtime> build_runtime(const Options& options, int& exit_code) {
  exit_code = 0;

  Runtime runtime;
  runtime.cwd = options.cwd.empty() ? std::filesystem::current_path()
                                    : std::filesystem::absolute(options.cwd);

  const std::filesystem::path session_dir =
      options.session_dir.empty() ? default_session_dir() : options.session_dir;

  if (!options.session_path.empty()) {
    runtime.session_path = options.session_path.is_absolute() ? options.session_path
                                                              : runtime.cwd / options.session_path;
  } else if (options.continue_latest) {
    const auto latest = latest_session(session_dir, runtime.cwd);
    if (!latest) {
      std::fprintf(stderr, "pi: 当前目录没有可继续的会话\n");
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
          session::Session::create(runtime.session_path, runtime.cwd.native()));
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "pi: 打开会话失败: %s\n", e.what());
    exit_code = 1;
    return std::nullopt;
  }

  const std::filesystem::path agent_dir = context::default_agent_dir();

  std::vector<std::string> warnings;
  const provider::ModelRegistry registry =
      provider::ModelRegistry::load(agent_dir, runtime.cwd, warnings);
  for (const auto& warning : warnings) {
    std::fprintf(stderr, "pi: %s\n", warning.c_str());
  }
  warnings.clear();

  provider::ModelResolveResult resolved;
  if (options.provider_set && !options.model_set) {
    for (const auto* candidate : registry.search(options.provider)) {
      if (candidate->provider == options.provider) {
        resolved.model = candidate;
        break;
      }
    }
  } else {
    resolved = registry.resolve(options.model, options.provider);
  }

  if (resolved.model == nullptr) {
    std::fprintf(stderr, "pi: 未知模型: %s\n",
                 options.provider_set ? (options.provider + "/" + options.model).c_str()
                                      : options.model.c_str());
    exit_code = 2;
    return std::nullopt;
  }
  runtime.model = *resolved.model;

  std::string api_key = options.api_key_set ? options.api_key : runtime.model.api_key;
  if (api_key.empty()) {
    const char* env_name = runtime.model.api == "anthropic-messages" ? "ANTHROPIC_API_KEY"
                           : runtime.model.provider == "deepseek"    ? "DEEPSEEK_API_KEY"
                                                                     : "OPENAI_API_KEY";
    if (const char* env = std::getenv(env_name); env != nullptr && *env != '\0') {
      api_key = env;
    }
  }
  if (api_key.empty() && !options.api_key_set) {
    if (const char* env = std::getenv("DEEPSEEK_API_KEY"); env != nullptr && *env != '\0') {
      api_key = env;
    }
  }
  if (api_key.empty()) {
    std::fprintf(stderr, "pi: 缺少 API key（--api-key、models.json 或对应环境变量）\n");
    exit_code = 2;
    return std::nullopt;
  }

  std::string api = options.api_set ? options.api : runtime.model.api;
  if (api == "google") {
    api = "google-generative-ai";
  } else if (api == "openai") {
    api = "openai-completions";
  } else if (api == "anthropic") {
    api = "anthropic-messages";
  }
  runtime.api = api;

  provider::Api provider_api = provider::Api::OpenAiCompletions;
  if (api == "anthropic-messages") {
    provider_api = provider::Api::AnthropicMessages;
  } else if (api == "openai-responses") {
    provider_api = provider::Api::OpenAiResponses;
  } else if (api == "google-generative-ai") {
    provider_api = provider::Api::GoogleGenerativeAi;
  }

  provider::Config config;
  config.base_url = options.base_url_set ? options.base_url : runtime.model.base_url;
  if (config.base_url.empty()) {
    config.base_url = api == "anthropic-messages"     ? "https://api.anthropic.com"
                      : api == "google-generative-ai" ? "https://generativelanguage.googleapis.com"
                      : api == "openai-responses"     ? "https://api.openai.com/v1"
                                                      : "https://api.deepseek.com";
  }
  config.api_key = std::move(api_key);
  config.model = runtime.model.id;
  config.provider = runtime.model.provider;
  config.max_retries = options.max_retries;

  runtime.provider = provider::make_provider(provider_api, std::move(config));

  runtime.resources = context::load_resources(agent_dir, runtime.cwd, options.skill_paths,
                                              options.prompt_template_paths, options.load_skills,
                                              options.load_prompt_templates);
  for (const auto& warning : runtime.resources.warnings) {
    std::fprintf(stderr, "pi: %s\n", warning.c_str());
  }

  runtime.tools = std::make_unique<agent::ToolRegistry>();
  tool::register_builtin_tools(*runtime.tools);

  runtime.mcp = mcp::Manager::start(agent_dir, runtime.cwd, options.mcp_enabled, warnings);
  for (const auto& tool : runtime.mcp->tools()) {
    runtime.tools->add(tool);
  }
  for (const auto& warning : warnings) {
    std::fprintf(stderr, "pi: %s\n", warning.c_str());
  }

  const std::vector<provider::ToolSpec> tool_specs = runtime.tools->specs();

  context::PromptOptions prompt_options;
  prompt_options.cwd = runtime.cwd;
  prompt_options.agent_dir = agent_dir;
  prompt_options.custom_prompt = options.system_prompt;
  prompt_options.append_system = options.system;
  prompt_options.load_context_files = options.load_context_files;
  prompt_options.tools = context::tool_infos(tool_specs);
  for (const auto& skill : runtime.resources.skills) {
    prompt_options.skills.push_back(
        context::SkillPromptInfo{skill.name, skill.description, skill.file_path.generic_string()});
  }

  const context::Prompt prompt = context::build_prompt(prompt_options);

  bool thinking = options.thinking && runtime.model.reasoning;
  std::string effort = options.effort;
  if (!resolved.thinking_level.empty()) {
    effort = resolved.thinking_level;
    thinking = thinking && effort != "off";
  }

  const std::string thinking_level = thinking ? effort : "off";
  context::ensure_selection(*runtime.session, runtime.model.provider, runtime.model.id,
                            thinking_level);
  context::ensure_system_prompt(*runtime.session, prompt, tool_specs);

  agent::AgentOptions agent_options;
  agent_options.system = prompt.render();
  agent_options.thinking = thinking;
  agent_options.effort = effort;
  agent_options.max_turns = options.max_turns;
  agent_options.cwd = runtime.cwd;
  agent_options.compaction.enabled = options.auto_compaction;
  agent_options.compaction.context_window =
      options.context_window_set ? options.context_window : runtime.model.context_window;
  agent_options.compaction.reserve_tokens = options.reserve_tokens;
  agent_options.compaction.keep_recent_tokens = options.keep_recent_tokens;
  runtime.agent_options = std::move(agent_options);

  return runtime;
}

} // namespace pi::cli
