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

  std::string api_key = options.api_key;
  if (api_key.empty()) {
    if (const char* env = std::getenv("DEEPSEEK_API_KEY"); env != nullptr && *env != '\0') {
      api_key = env;
    }
  }
  if (api_key.empty()) {
    std::fprintf(stderr, "pi: 缺少 API key（--api-key 或 DEEPSEEK_API_KEY）\n");
    exit_code = 2;
    return std::nullopt;
  }

  provider::Config config;
  config.base_url = options.base_url;
  config.api_key = std::move(api_key);
  config.model = options.model;
  config.max_retries = options.max_retries;

  runtime.provider = options.api == "anthropic"
                         ? provider::make_anthropic_provider(std::move(config))
                         : provider::make_openai_provider(std::move(config));

  runtime.tools = std::make_unique<agent::ToolRegistry>();
  tool::register_builtin_tools(*runtime.tools);

  const std::vector<provider::ToolSpec> tool_specs = runtime.tools->specs();

  context::PromptOptions prompt_options;
  prompt_options.cwd = runtime.cwd;
  prompt_options.agent_dir = context::default_agent_dir();
  prompt_options.custom_prompt = options.system_prompt;
  prompt_options.append_system = options.system;
  prompt_options.load_context_files = options.load_context_files;
  prompt_options.tools = context::tool_infos(tool_specs);

  const context::Prompt prompt = context::build_prompt(prompt_options);

  const std::string provider_name = options.api == "anthropic" ? "anthropic" : "deepseek";
  const std::string thinking_level = options.thinking ? options.effort : "off";

  context::ensure_selection(*runtime.session, provider_name, options.model, thinking_level);
  context::ensure_system_prompt(*runtime.session, prompt, tool_specs);

  agent::AgentOptions agent_options;
  agent_options.system = prompt.render();
  agent_options.thinking = options.thinking;
  agent_options.effort = options.effort;
  agent_options.max_turns = options.max_turns;
  agent_options.cwd = runtime.cwd;
  agent_options.compaction.enabled = options.auto_compaction;
  agent_options.compaction.context_window = options.context_window;
  agent_options.compaction.reserve_tokens = options.reserve_tokens;
  agent_options.compaction.keep_recent_tokens = options.keep_recent_tokens;
  runtime.agent_options = std::move(agent_options);

  return runtime;
}

} // namespace pi::cli
