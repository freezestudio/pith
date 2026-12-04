#include "cli/args.hpp"

#include "base/fs.hpp"
#include "config/tool_filter.hpp"

#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>
#include <vector>

namespace pi::cli {

using namespace pi::config;

namespace {

bool parse_int(std::string_view text, int& out) {
  if (text.empty()) {
    return false;
  }
  const auto* begin = text.data();
  const auto* end = begin + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, out);
  return ec == std::errc{} && ptr == end;
}

bool is_thinking_level(std::string_view value) {
  return value == "off" || value == "minimal" || value == "low" || value == "medium" ||
         value == "high" || value == "xhigh" || value == "max";
}

bool is_tool_execution_mode(std::string_view value) {
  return value == "parallel" || value == "sequential";
}

bool is_cache_retention(std::string_view value) {
  return value == "none" || value == "short" || value == "long";
}

bool is_cache_warming_mode(std::string_view value) {
  return value == "off" || value == "idle" || value == "streaming";
}

bool is_permission_mode(std::string_view value) {
  return value == "allow" || value == "ask" || value == "deny";
}

bool is_sandbox_mode(std::string_view value) {
  return value == "off" || value == "workspace";
}

std::string normalize_effort(std::string_view value) {
  if (value == "minimal" || value == "low") {
    return "low";
  }
  if (value == "xhigh" || value == "max") {
    return "max";
  }
  return std::string{value};
}

// 这些选项后面紧跟一个值；检查前置参数时跳过值，避免把值误判成子命令。
bool takes_value(std::string_view arg) {
  static constexpr std::string_view kValueFlags[] = {
      "--mode",          "--tui-mode",        "--api",          "--provider",
      "--model",         "--models",          "--base-url",     "--api-key",
      "--system",        "--system-prompt",   "--append-system-prompt",
      "--thinking",      "--effort",          "--max-turns",    "--context-window",
      "--reserve-tokens", "--keep-recent-tokens", "--max-retries", "--cwd",
      "--agent-dir",     "--session",         "--session-id",   "--name",
      "--fork",          "--session-dir",     "--export",       "--export-html",
      "--theme",         "--use-theme",       "--keybindings",  "--extension",
      "--skill",         "--prompt-template", "--plugin",       "--tools",
      "--exclude-tools", "--tool-execution",  "--cache-retention",
      "--cache-warming", "--permission-mode", "--sandbox",      "-t",
      "-xt",             "-e",                "-n",
  };
  return std::ranges::any_of(kValueFlags, [&](std::string_view flag) { return arg == flag; });
}

} // namespace

bool is_subcommand(std::string_view command) {
  return command == "auth" || command == "mcp" || command == "migrate" ||
         command == "plugin" || command == "doctor" || command == "sign" ||
         command == "verify" || command == "sandbox" || command == "update";
}

std::string check_subcommand_prefix(int argc, char** argv) {
  std::string first_flag;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg{argv[i]};
    if (is_subcommand(arg)) {
      if (first_flag.empty()) {
        return {};
      }
      return "选项 " + first_flag + " 位于子命令 " + std::string{arg} +
             " 之前；子命令前只支持 --agent-dir/--cwd，其他选项请放在子命令之后";
    }
    // 显式 print/help/version/列表模式按普通 CLI 处理，允许 prompt 中出现子命令词。
    if (arg == "-p" || arg == "--print" || arg == "-h" || arg == "--help" ||
        arg == "-v" || arg == "--version" || arg == "--selftest" ||
        arg == "--list-sessions" || arg == "--list-models" ||
        arg.rfind("--list-models=", 0) == 0) {
      return {};
    }
    if (arg == "--agent-dir" || arg == "--cwd") {
      ++i; // 跳过值
      continue;
    }
    if (arg.rfind("--agent-dir=", 0) == 0 || arg.rfind("--cwd=", 0) == 0) {
      continue;
    }
    if (!arg.empty() && arg.front() == '-') {
      if (first_flag.empty()) {
        first_flag = std::string{arg};
      }
      if (takes_value(arg)) {
        ++i; // 跳过该选项的值
      }
      continue;
    }
    // 非选项 token：可能是 prompt 或未知选项的值；停止扫描，避免误判。
    return {};
  }
  return {};
}

ParseResult parse_args(int argc, char** argv) {
  ParseResult result;
  Options& options = result.options;

  std::vector<std::string> positional;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];

    auto take_value = [&](const char* name, std::string& out) -> int {
      const std::string_view view{name};
      if (arg == view) {
        if (i + 1 >= argc) {
          result.error = "选项 " + std::string{name} + " 缺少参数";
          return -1;
        }
        out = argv[++i];
        return 1;
      }
      const std::string prefix = std::string{name} + "=";
      if (arg.rfind(prefix, 0) == 0) {
        out = arg.substr(prefix.size());
        return 1;
      }
      return 0;
    };

    if (arg == "-h" || arg == "--help") {
      options.help = true;
      continue;
    }
    if (arg == "--version" || arg == "-v") {
      options.version = true;
      continue;
    }
    if (arg == "--selftest") {
      options.selftest = true;
      continue;
    }
    if (arg == "-p" || arg == "--print") {
      // 默认即 print；不要覆盖显式指定的 --mode json。
      options.print_forced = true;
      continue;
    }
    if (arg == "-c" || arg == "--continue") {
      options.continue_latest = true;
      continue;
    }
    if (arg == "-r" || arg == "--resume") {
      options.resume = true;
      continue;
    }
    {
      std::string text;
      int matched_name = take_value("--name", text);
      if (matched_name == 0) {
        matched_name = take_value("-n", text);
      }
      if (matched_name != 0) {
        if (matched_name < 0) {
          return result;
        }
        options.session_name = text;
        options.session_name_set = true;
        continue;
      }
    }
    {
      std::string text;
      int sid_match = take_value("--session-id", text);
      if (sid_match != 0) {
        if (sid_match < 0) {
          return result;
        }
        options.session_id = text;
        if (text.empty()) {
          result.error = "--session-id 不能为空";
          return result;
        }
        continue;
      }
    }
    if (arg == "--list-sessions") {
      options.list_sessions = true;
      continue;
    }
    if (arg == "--no-session") {
      options.no_session = true;
      continue;
    }
    if (arg == "--list-models") {
      options.list_models = true;
      continue;
    }
    {
      std::string text;
      int export_match = take_value("--export", text);
      if (export_match == 0) {
        export_match = take_value("--export-html", text);
      }
      if (export_match != 0) {
        if (export_match < 0) {
          return result;
        }
        options.export_html = true;
        options.export_input = pi::fs::from_utf8(text);
        continue;
      }
    }
    if (arg.rfind("--list-models=", 0) == 0) {
      options.list_models = true;
      options.list_models_search = arg.substr(std::string_view{"--list-models="}.size());
      continue;
    }
    if (arg == "--no-skills" || arg == "-ns") {
      options.load_skills = false;
      continue;
    }
    {
      std::string text;
      int extension_match = take_value("--extension", text);
      if (extension_match == 0) {
        extension_match = take_value("-e", text);
      }
      if (extension_match != 0) {
        if (extension_match < 0) {
          return result;
        }
        options.extension_paths.push_back(text);
        continue;
      }
    }
    if (arg == "--no-extensions" || arg == "-ne") {
      options.load_extensions = false;
      continue;
    }
    if (arg == "--allow-unsigned-plugin") {
      options.allow_unsigned_plugins = true;
      continue;
    } else if (arg == "--allow-unsandboxed-native-plugins") {
      options.allow_unsandboxed_native_plugins = true;
      continue;
    } else if (arg == "--plugin-debug") {
      options.plugin_debug = true;
      continue;
    } else if (arg == "--no-plugins") {
      options.load_plugins = false;
      continue;
    }
    if (arg == "--plugin") {
      if (i + 1 >= argc) {
        result.error = "--plugin 需要路径";
        return result;
      }
      options.plugin_paths.push_back(argv[++i]);
      continue;
    }
    {
      std::string text;
      int theme_match = take_value("--theme", text);
      if (theme_match != 0) {
        if (theme_match < 0) {
          return result;
        }
        options.theme_paths.push_back(text);
        continue;
      }
    }
    {
      int theme_match = take_value("--use-theme", options.use_theme);
      if (theme_match != 0) {
        if (theme_match < 0) {
          return result;
        }
        continue;
      }
    }
    if (arg == "--no-themes") {
      options.load_themes = false;
      continue;
    }
    {
      std::string text;
      int binding_match = take_value("--keybindings", text);
      if (binding_match != 0) {
        if (binding_match < 0) {
          return result;
        }
        options.keybinding_paths.push_back(text);
        continue;
      }
    }
    if (arg == "--no-keybindings") {
      options.load_keybindings = false;
      continue;
    }
    if (arg == "--no-prompt-templates" || arg == "-np") {
      options.load_prompt_templates = false;
      continue;
    }
    if (arg == "--compat-pi") {
      options.compat_pi = true;
      continue;
    }
    if (arg == "--inherit-pi-resources") {
      options.inherit_pi_resources = true;
      options.inherit_pi_resources_set = true;
      continue;
    }
    if (arg == "--no-inherit-pi-resources") {
      options.inherit_pi_resources = false;
      options.inherit_pi_resources_set = true;
      continue;
    }
    if (arg == "--no-mcp") {
      options.mcp_enabled = false;
      continue;
    }
    if (arg == "--no-defer-mcp-tools") {
      options.defer_mcp_tools = false;
      continue;
    }
    if (arg == "--defer-mcp-tools") {
      options.defer_mcp_tools = true;
      continue;
    }
    if (arg == "--approve" || arg == "-a") {
      options.project_trust_set = true;
      options.project_trusted = true;
      continue;
    }
    if (arg == "--no-approve" || arg == "-na") {
      options.project_trust_set = true;
      options.project_trusted = false;
      continue;
    }
    if (arg == "--no-tools" || arg == "-nt") {
      options.no_tools = true;
      continue;
    }
    if (arg == "--no-builtin-tools" || arg == "-nbt") {
      options.no_builtin_tools = true;
      continue;
    }
    if (arg == "--no-thinking") {
      options.thinking = false;
      options.thinking_set = true;
      options.thinking_level = "off";
      continue;
    }
    if (arg == "--thinking") {
      options.thinking = true;
      options.thinking_set = true;
      if (i + 1 < argc) {
        const std::string_view next{argv[i + 1]};
        if (is_thinking_level(next)) {
          ++i;
          options.thinking_level = std::string{next};
          if (next == "off") {
            options.thinking = false;
          } else {
            options.thinking = true;
            options.effort = normalize_effort(next);
          }
        }
      }
      continue;
    }
    if (arg.rfind("--thinking=", 0) == 0) {
      // 注意：不能直接持有 arg.substr() 临时对象的 view（悬垂）。
      const std::string_view value{arg.data() + 11, arg.size() - 11};
      if (!is_thinking_level(value)) {
        result.error = "--thinking 只支持 off/minimal/low/medium/high/xhigh/max";
        return result;
      }
      options.thinking = value != "off";
      options.thinking_set = true;
      options.thinking_level = std::string{value};
      if (options.thinking) {
        options.effort = normalize_effort(value);
      }
      continue;
    }
    if (arg == "--no-context-files" || arg == "-nc") {
      options.load_context_files = false;
      continue;
    }
    if (arg == "--no-auto-compact") {
      options.auto_compaction = false;
      continue;
    }
    if (arg == "--") {
      for (++i; i < argc; ++i) {
        const std::string rest = argv[i];
        if (rest.size() > 1 && rest[0] == '@') {
          options.file_args.push_back(rest.substr(1));
        } else {
          positional.emplace_back(rest);
        }
      }
      break;
    }

    int matched = 0;
    {
      std::string text;
      int tool_match = take_value("--tools", text);
      if (tool_match == 0) {
        tool_match = take_value("-t", text);
      }
      if (tool_match != 0) {
        if (tool_match < 0) {
          return result;
        }
        options.tool_allow = split_tool_list(text);
        continue;
      }
    }
    {
      std::string text;
      if ((matched = take_value("--tui-mode", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        options.tui_mode = text;
        options.tui_mode_set = true;
        continue;
      }
    }
    {
      std::string text;
      int tool_match = take_value("--exclude-tools", text);
      if (tool_match == 0) {
        tool_match = take_value("-xt", text);
      }
      if (tool_match != 0) {
        if (tool_match < 0) {
          return result;
        }
        options.tool_exclude = split_tool_list(text);
        continue;
      }
    }
    {
      std::string text;
      if ((matched = take_value("--tool-execution", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!is_tool_execution_mode(text)) {
          result.error = "--tool-execution 只支持 parallel/sequential";
          return result;
        }
        options.tool_execution = text;
        options.tool_execution_set = true;
        continue;
      }
    }
    {
      std::string text;
      if ((matched = take_value("--cache-retention", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!is_cache_retention(text)) {
          result.error = "--cache-retention 只支持 none/short/long";
          return result;
        }
        options.cache_retention = text;
        options.cache_retention_set = true;
        continue;
      }
    }
    {
      std::string text;
      if ((matched = take_value("--cache-warming", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!is_cache_warming_mode(text)) {
          result.error = "--cache-warming 只支持 off/idle/streaming";
          return result;
        }
        options.cache_warming = text;
        options.cache_warming_set = true;
        continue;
      }
    }
    {
      std::string text;
      if ((matched = take_value("--permission-mode", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!is_permission_mode(text)) {
          result.error = "--permission-mode 只支持 allow/ask/deny";
          return result;
        }
        options.permission_mode = text;
        options.permission_mode_set = true;
        continue;
      }
    }
    {
      std::string text;
      if ((matched = take_value("--sandbox", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!is_sandbox_mode(text)) {
          result.error = "--sandbox 只支持 off/workspace";
          return result;
        }
        options.sandbox = text;
        options.sandbox_set = true;
        continue;
      }
    }
    if ((matched = take_value("--mode", options.mode)) != 0) {
      if (matched < 0) {
        return result;
      }
      continue;
    }
    if ((matched = take_value("--api", options.api)) != 0) {
      if (matched < 0) {
        return result;
      }
      options.api_set = true;
      continue;
    }
    {
      std::string text;
      if ((matched = take_value("--models", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        options.models = split_tool_list(text);
        continue;
      }
    }
    if ((matched = take_value("--provider", options.provider)) != 0) {
      if (matched < 0) {
        return result;
      }
      options.provider_set = true;
      continue;
    }
    if ((matched = take_value("--model", options.model)) != 0) {
      if (matched < 0) {
        return result;
      }
      options.model_set = true;
      continue;
    }
    if ((matched = take_value("--base-url", options.base_url)) != 0) {
      if (matched < 0) {
        return result;
      }
      options.base_url_set = true;
      continue;
    }
    if ((matched = take_value("--api-key", options.api_key)) != 0) {
      if (matched < 0) {
        return result;
      }
      options.api_key_set = true;
      continue;
    }
    if ((matched = take_value("--system", options.system)) != 0) {
      if (matched < 0) {
        return result;
      }
      continue;
    }
    if ((matched = take_value("--system-prompt", options.system_prompt)) != 0) {
      if (matched < 0) {
        return result;
      }
      continue;
    }
    {
      std::string text;
      if ((matched = take_value("--append-system-prompt", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!options.system.empty()) {
          options.system += "\n\n";
        }
        options.system += text;
        continue;
      }
    }
    {
      std::string text;
      if ((matched = take_value("--effort", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!is_thinking_level(text)) {
          result.error = "--effort 只支持 off/minimal/low/medium/high/xhigh/max";
          return result;
        }
        options.thinking_level = text;
        options.thinking_set = true;
        if (text == "off") {
          options.thinking = false;
        } else {
          options.thinking = true;
          options.effort = normalize_effort(text);
        }
        continue;
      }
    }

    {
      std::string text;
      if ((matched = take_value("--session", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        options.session_path = pi::fs::from_utf8(text);
        continue;
      }
      if ((matched = take_value("--fork", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        options.fork_ref = text;
        continue;
      }
      if ((matched = take_value("--cwd", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        options.cwd = pi::fs::from_utf8(text);
        continue;
      }
      if ((matched = take_value("--agent-dir", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        options.agent_dir = pi::fs::from_utf8(text);
        options.agent_dir_set = true;
        continue;
      }
      if ((matched = take_value("--session-dir", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        options.session_dir = pi::fs::from_utf8(text);
        continue;
      }
      if ((matched = take_value("--max-turns", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!parse_int(text, options.max_turns)) {
          result.error = "--max-turns 必须是整数";
          return result;
        }
        continue;
      }
      if ((matched = take_value("--context-window", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!parse_int(text, options.context_window)) {
          result.error = "--context-window 必须是整数";
          return result;
        }
        options.context_window_set = true;
        continue;
      }
      if ((matched = take_value("--reserve-tokens", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!parse_int(text, options.reserve_tokens)) {
          result.error = "--reserve-tokens 必须是整数";
          return result;
        }
        continue;
      }
      if ((matched = take_value("--keep-recent-tokens", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!parse_int(text, options.keep_recent_tokens)) {
          result.error = "--keep-recent-tokens 必须是整数";
          return result;
        }
        continue;
      }
      if ((matched = take_value("--max-retries", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        if (!parse_int(text, options.max_retries)) {
          result.error = "--max-retries 必须是整数";
          return result;
        }
        continue;
      }
      if ((matched = take_value("--skill", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        options.skill_paths.push_back(text);
        continue;
      }
      if ((matched = take_value("--prompt-template", text)) != 0) {
        if (matched < 0) {
          return result;
        }
        options.prompt_template_paths.push_back(text);
        continue;
      }
    }

    if (!arg.empty() && arg[0] == '-') {
      result.error = "未知选项: " + arg;
      return result;
    }
    if (arg.size() > 1 && arg[0] == '@') {
      options.file_args.push_back(arg.substr(1));
      continue;
    }
    positional.push_back(arg);
  }

  for (const auto& part : positional) {
    if (!options.prompt.empty()) {
      options.prompt.push_back(' ');
    }
    options.prompt += part;
  }

  if (options.mode != "print" && options.mode != "json" && options.mode != "rpc" &&
      options.mode != "tui") {
    result.error = "--mode 只支持 print、json、rpc 或 tui";
  } else if (options.tui_mode != "regular" && options.tui_mode != "fullscreen") {
    result.error = "--tui-mode 只支持 regular 或 fullscreen";
  } else if (options.api != "openai" && options.api != "anthropic" &&
             options.api != "openai-responses" && options.api != "google" &&
             options.api != "azure-openai-completions" && options.api != "azure-openai-responses") {
    result.error = "--api 只支持 openai、anthropic、openai-responses、google 或 azure-*";
  } else if (options.max_turns < 0) {
    result.error = "--max-turns 不能为负数";
  } else if (options.context_window <= 0) {
    result.error = "--context-window 必须是正整数";
  } else if (options.reserve_tokens < 0) {
    result.error = "--reserve-tokens 不能为负数";
  } else if (options.keep_recent_tokens <= 0) {
    result.error = "--keep-recent-tokens 必须是正整数";
  } else if (options.max_retries < 0) {
    result.error = "--max-retries 不能为负数";
  } else if (options.continue_latest && !options.session_path.empty()) {
    result.error = "--continue 与 --session 不能同时使用";
  } else if (!options.fork_ref.empty() &&
             (!options.session_path.empty() || options.continue_latest || options.no_session)) {
    result.error = "--fork 不能与 --session/--continue/--no-session 同时使用";
  } else if (options.no_session && (!options.session_path.empty() || options.continue_latest)) {
    result.error = "--no-session 不能与 --session/--continue 同时使用";
  } else if (options.resume && (!options.session_path.empty() || options.continue_latest ||
                                !options.fork_ref.empty() || options.no_session)) {
    result.error = "--resume 不能与 --session/--continue/--fork/--no-session 同时使用";
  } else if (!options.session_id.empty() &&
             (!options.session_path.empty() || options.continue_latest ||
              !options.fork_ref.empty() || options.no_session || options.resume)) {
    result.error = "--session-id 不能与 --session/--continue/--fork/--resume/--no-session 同时使用";
  } else if (!options.session_id.empty() &&
             options.session_id.find_first_not_of(
                 "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") !=
                 std::string::npos) {
    result.error = "--session-id 只允许字母、数字、- _ .";
  }

  return result;
}

std::string help_text() {
  return R"(pith —— pi 核心功能的 C++ 移植

用法:
  pith [选项] "prompt"
  pith [选项] @prompt.md "prompt"
  echo "prompt" | pith
  pith [选项]                     # 交互界面（TTY 默认）
  pith [选项] -- "以 - 开头的提示"

命令:
  pith auth <command>             登录/登出、查看凭据、检查 provider
  pith mcp <command>              管理 MCP servers（list/tools/resources/call/add/remove）
  pith migrate [选项]             从 pi 迁移 settings/models/mcp/trust/资源
  pith plugin <command>           管理插件、生成密钥、签名与信任
  pith doctor [选项]              环境体检（默认只读，支持 --fix）
  pith sign <file> [选项]         用 Ed25519 签名发布产物
  pith verify <file> [选项]       验证发布产物签名
  pith update [选项]              检查发布源最新版本（--url/PITH_UPDATE_URL）
  pith <command> --help           查看子命令帮助

输出与模式:
  -p, --print                     一次性执行并输出最终回答
  --mode <print|json|rpc|tui>     输出模式；rpc/tui 见 docs/11、docs/12
  --tui-mode <regular|fullscreen> TUI 模式，默认 fullscreen
  --list-models[=search]          列出模型（可选模糊搜索）
  --export, --export-html <session>
                                  导出会话为 HTML；位置参数指定输出路径
  --selftest                      运行内部冒烟测试
  -h, --help                      显示帮助
  -v, --version                   显示版本

模型与 provider:
  --provider <name>               provider 过滤（models.json / 内置）
  --model <id|provider/id>        模型，支持 :thinking 后缀与模糊匹配
  --models <patterns>             Ctrl+P 循环的模型（逗号分隔，支持通配/子串）
  --api <openai|anthropic|openai-responses|google|azure-*|bedrock>
                                  协议，默认由模型决定
  --base-url <url>                API 地址（覆盖 models.json）
  --api-key <key>                 API key（覆盖 models.json / 环境变量）
  --thinking <level>              off/minimal/low/medium/high/xhigh/max
  --effort <level>                --thinking 的别名，默认 high
  --no-thinking                   关闭思考模式
  --cache-retention <mode>        prompt cache：none/short/long
  --cache-warming <mode>          缓存预热：off/idle/streaming，默认 idle
  --max-retries <n>               provider 重试次数，默认 3

会话:
  --session <path|id>             指定会话（路径或文件名/ID 子串）
  --session-id <id>               使用当前目录中指定 ID 的会话，不存在则创建
  --name, -n <name>               设置会话显示名
  -c, --continue                  继续当前目录最近的会话
  -r, --resume                    交互式选择当前目录的会话
  --fork <path|id>                复制会话到当前目录并继续
  --no-session                    不持久化会话（临时文件，退出删除）
  --list-sessions                 列出当前目录的会话
  --session-dir <dir>             会话根目录，默认 <agent-dir>/sessions

上下文与提示词:
  --system-prompt <text>          替换默认 system preamble
  --append-system-prompt <text>   追加系统提示（可重复）
  --system <text>                 --append-system-prompt 的别名
  --no-context-files, -nc         不加载 AGENTS.md / CLAUDE.md
  --context-window <n>            上下文窗口 token 数，默认 1000000
  --reserve-tokens <n>            压缩触发预留，默认 16384
  --keep-recent-tokens <n>        压缩后保留的近期 token，默认 20000
  --no-auto-compact               关闭自动上下文压缩
  --max-turns <n>                 最大轮数；0 表示不限，默认 0
  --skill <path>                  加载 skill 文件或目录（可重复）
  --no-skills, -ns                关闭 skills 发现
  --prompt-template <path>        加载 prompt 模板（可重复）
  --no-prompt-templates, -np      关闭模板发现

工具、权限与沙箱:
  --no-tools, -nt                 禁用所有工具
  --no-builtin-tools, -nbt        禁用内置工具，保留 MCP/自定义工具
  --tools, -t <list>              工具白名单（逗号分隔，支持 * ? 与 +name/-name）
  --exclude-tools, -xt <list>     工具黑名单（逗号分隔，作用于全部工具）
  --tool-execution <mode>         parallel（默认）/ sequential
  --permission-mode <mode>        工具权限默认模式：allow/ask/deny，默认 allow
  --sandbox <mode>                工作区沙箱：off/workspace

扩展、插件与资源:
  --extension, -e <path>          加载 JSON 扩展（文件/目录，可重复）
  --no-extensions, -ne            关闭扩展发现
  --plugin <path>                 加载进程外插件（可重复）
  --no-plugins                    关闭插件发现
  --allow-unsigned-plugin         允许未签名的 native 插件（默认拒绝）
  --allow-unsandboxed-native-plugins
                                  workspace 沙箱下仍加载进程内 native 插件（默认跳过）
  --plugin-debug                  输出插件钩子诊断
  --theme <path>                  加载主题文件/目录（可重复）
  --use-theme <name>              选择主题名（dark/light/自定义）
  --no-themes                     关闭主题目录发现
  --keybindings <path>            加载 keybindings.json（可重复）
  --no-keybindings                关闭 keybindings 发现

目录、兼容与 MCP:
  --cwd <dir>                     工具与相对路径的基准目录
  --agent-dir <dir>               pith agent home，默认 ~/.pith
  --compat-pi                     使用 pi 的 ~/.pi/agent 与项目 .pi 目录
  --inherit-pi-resources          只读继承 pi 的 skills/prompts/themes/keybindings
  --no-inherit-pi-resources       关闭 settings.inheritPiResources
  --approve, -a                   信任本次运行的项目 .pith / AGENTS 资源
  --no-approve, -na               忽略项目本地资源
  --no-mcp                        不启动 MCP servers
  --no-defer-mcp-tools            MCP 工具直接声明（默认由 tool_search 按需加载）
  --defer-mcp-tools               恢复 MCP 工具默认延迟声明
  --                              结束选项解析，后续参数作为 prompt/@file

示例:
  pith                                    # 交互界面
  pith "解释这个仓库的架构"
  pith -p "列出 src 下的 .cpp 文件"
  pith -p -- "- 总结这些要点"
  pith @prompt.md @image.png "看图并实现"
  pith -c "继续刚才的任务"
  pith --model openai/gpt-5 "重构这个模块"
  pith --model sonnet:high "解决这个复杂问题"
  pith --tools read,grep,find,ls -p "只读审查 src"
  pith --exclude-tools bash -p "不要执行命令"
  pith --export ~/.pith/sessions/session.jsonl out.html
  pith auth login anthropic
  pith mcp list --tools
  pith doctor --json --strict
  pith plugin list --json
  pith verify dist/pith.tar.gz --key-id pith-release-2026

环境变量:
  PITH_AGENT_DIR                  agent 目录（默认 ~/.pith）
  PITH_PLUGIN_DEBUG=1             输出插件钩子诊断
  PITH_TUI_STATS=1                TUI footer 显示帧耗时
  PITH_OAUTH_PASTE=1              OAuth 使用复制码模式
  NO_COLOR=1                      关闭 ANSI 颜色
  DEEPSEEK_API_KEY                DeepSeek
  OPENAI_API_KEY                  OpenAI
  ANTHROPIC_API_KEY               Anthropic
  ANTHROPIC_AUTH_TOKEN            Anthropic Bearer（优先于 API key）
  GEMINI_API_KEY                  Google Gemini
  OPENROUTER_API_KEY              OpenRouter
  GROQ_API_KEY                    Groq
  MISTRAL_API_KEY                 Mistral
  XAI_API_KEY                     xAI
  TOGETHER_API_KEY                Together
  FIREWORKS_API_KEY               Fireworks
  CEREBRAS_API_KEY                Cerebras
  AZURE_OPENAI_API_KEY            Azure OpenAI
  AWS_ACCESS_KEY_ID / AWS_SECRET_ACCESS_KEY / AWS_REGION
                                  Amazon Bedrock
  其它 provider 的环境变量见 models.json 与 docs/16

内置工具:
  read / write / edit / bash / grep / find / ls
  tool_search                     按需激活 deferred 工具（如 MCP）

文档:
  docs/10-cli模块.md              CLI 与子命令
  docs/11-rpc模块.md              RPC 协议
  docs/12-tui模块.md              TUI 交互
  docs/16-models与资源.md         模型、skills、prompt templates
  docs/17-mcp模块.md              MCP
  docs/21-权限与批准.md           权限策略
  docs/22-沙箱.md                 工作区沙箱
  docs/23-路径与迁移.md           路径、pi 兼容与迁移
  docs/28-插件SDK-v1.md           插件 SDK
)";
}

} // namespace pi::cli
