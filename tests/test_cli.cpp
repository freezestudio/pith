#include "cli/args.hpp"
#include "platform/process.hpp"
#include "base/fs.hpp"
#include "cli/doctor_cli.hpp"
#include "cli/sign_cli.hpp"
#include "cli/update_cli.hpp"
#include "config/file_args.hpp"
#include "cli/migrate.hpp"
#include "plugin/signature.hpp"
#include "config/paths.hpp"
#include "config/tool_filter.hpp"
#include "context/prompt.hpp"
#include "context/settings.hpp"
#include "session/store.hpp"
#include "base/glob.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using Json = pi::Json;

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

pi::cli::ParseResult parse(std::vector<std::string> args) {
  std::vector<char*> argv;
  argv.push_back(const_cast<char*>("pi"));
  for (auto& arg : args) {
    argv.push_back(arg.data());
  }
  return pi::cli::parse_args(static_cast<int>(argv.size()), argv.data());
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-cli-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void test_basic_args() {
  auto result = parse({"hello"});
  check(result.error.empty(), "args: 基本 prompt 无错误");
  check(result.options.prompt == "hello", "args: prompt");
  check(result.options.mode == "print", "args: 默认 print");
  check(result.options.api == "openai", "args: 默认 api");
  check(result.options.model == "deepseek-flash", "args: 默认模型");
  check(result.options.thinking, "args: 默认开启 thinking");

  result = parse({"-p", "你好", "世界"});
  check(result.options.prompt == "你好 世界", "args: 多段 prompt 拼接");
  check(result.options.print_forced, "args: -p 标记显式 print");

  result = parse({"你好"});
  check(!result.options.print_forced, "args: 位置参数不强制 print");

  result = parse({"--mode=json", "hi"});
  check(result.options.mode == "json", "args: --mode=json");

  result = parse({"--mode", "json", "-p", "hi"});
  check(result.options.mode == "json", "args: -p 不覆盖 --mode json");

  result = parse({"--mode", "rpc"});
  check(result.options.mode == "rpc", "args: --mode rpc");

  result = parse({"--api", "anthropic", "hi"});
  check(result.options.api == "anthropic", "args: --api anthropic");

  result = parse({"--api", "google", "hi"});
  check(result.options.api == "google" && result.options.api_set, "args: --api google");

  result = parse({"--api", "openai-responses", "hi"});
  check(result.options.api == "openai-responses", "args: --api openai-responses");

  result = parse({"--no-thinking", "hi"});
  check(!result.options.thinking, "args: --no-thinking");

  result = parse({"--model", "m1", "--base-url", "http://x", "--api-key", "k", "--system", "sys",
                  "--effort", "low", "--max-turns", "7", "hi"});
  check(result.options.model == "m1", "args: model");
  check(result.options.base_url == "http://x", "args: base-url");
  check(result.options.api_key == "k", "args: api-key");
  check(result.options.system == "sys", "args: system");
  check(result.options.effort == "low", "args: effort");
  check(result.options.max_turns == 7, "args: max-turns");

  check(parse({"hi"}).options.defer_mcp_tools, "args: MCP 工具默认延迟加载");
  check(!parse({"--no-defer-mcp-tools", "hi"}).options.defer_mcp_tools,
        "args: --no-defer-mcp-tools");
  check(parse({"--plugin", "/tmp/p", "hi"}).options.plugin_paths.size() == 1,
        "args: --plugin");
  check(!parse({"--no-plugins", "hi"}).options.load_plugins, "args: --no-plugins");
  check(parse({"--allow-unsigned-plugin", "hi"}).options.allow_unsigned_plugins,
        "args: --allow-unsigned-plugin");
  check(parse({"--allow-unsandboxed-native-plugins", "hi"}).options.allow_unsandboxed_native_plugins,
        "args: --allow-unsandboxed-native-plugins");
  check(parse({"--plugin-debug", "hi"}).options.plugin_debug, "args: --plugin-debug");
  check(parse({"--allow-unsigned-plugin", "hi"}).error.empty(),
        "args: 插件安全选项不再被误判为未知选项");

  result = parse({"--system-prompt", "base", "--append-system-prompt", "one",
                  "--append-system-prompt", "two"});
  check(result.options.system_prompt == "base", "args: system-prompt");
  check(result.options.system == "one\n\ntwo", "args: append-system-prompt 可重复");

  result = parse({"--no-context-files", "hi"});
  check(!result.options.load_context_files, "args: no-context-files");

  result = parse({"--provider", "deepseek", "--model", "deepseek-v4-pro", "hi"});
  check(result.options.provider_set && result.options.provider == "deepseek", "args: provider");
  check(result.options.model_set && result.options.model == "deepseek-v4-pro", "args: model set");
  check(result.options.api_set == false, "args: api 未显式设置");

  result = parse({"--list-models", "--list-models=sonnet"});
  check(result.options.list_models && result.options.list_models_search == "sonnet",
        "args: list-models 搜索");

  result = parse({"--skill", "a", "--skill", "b", "--prompt-template", "t", "--no-skills",
                  "--no-prompt-templates"});
  check(result.options.skill_paths.size() == 2, "args: skill 路径");
  check(result.options.prompt_template_paths.size() == 1, "args: 模板路径");
  check(!result.options.load_skills && !result.options.load_prompt_templates,
        "args: 关闭 skills/templates");

  result = parse({"--session", "/tmp/a.jsonl", "hi"});
  check(result.options.session_path == "/tmp/a.jsonl", "args: session");

  result = parse({"-c", "hi"});
  check(result.options.continue_latest, "args: continue");

  result = parse({"--list-sessions"});
  check(result.options.list_sessions, "args: list-sessions");

  result = parse({"--", "-p", "--mode"});
  check(result.options.prompt == "-p --mode", "args: -- 后全部作为 prompt");
}

void test_thinking_and_files() {
  auto result = parse({"--thinking", "minimal", "hi"});
  check(result.error.empty() && result.options.thinking, "args: thinking minimal");
  check(result.options.effort == "low", "args: minimal 映射 low");
  check(result.options.thinking_level == "minimal", "args: 保留 minimal 级别");
  check(result.options.thinking_set, "args: thinking_set");
  check(result.options.prompt == "hi", "args: thinking 不吞 prompt");

  result = parse({"--thinking", "off", "hi"});
  check(!result.options.thinking && result.options.thinking_level == "off", "args: thinking off");
  check(result.options.thinking_set, "args: thinking off 标记显式");

  result = parse({"--model", "deepseek-flash", "hi"});
  check(!result.options.thinking_set, "args: --model 不标记 thinking 显式");

  result = parse({"--thinking=xhigh", "hi"});
  check(result.options.thinking && result.options.effort == "max", "args: thinking xhigh 映射 max");
  check(result.options.thinking_level == "xhigh", "args: 保留 xhigh 级别");

  result = parse({"--effort", "medium", "hi"});
  check(result.options.thinking && result.options.effort == "medium", "args: effort medium");
  check(result.options.thinking_level == "medium", "args: effort 保留级别");

  result = parse({"@a.txt", "hi"});
  check(result.options.file_args.size() == 1 && result.options.file_args[0] == "a.txt",
        "args: @file");
  check(result.options.prompt == "hi", "args: @file 不进入 prompt");

  result = parse({"--", "@b.txt", "hi"});
  check(result.options.file_args.size() == 1 && result.options.file_args[0] == "b.txt",
        "args: -- 后的 @file");

  result = parse({"--no-tools", "hi"});
  check(result.options.no_tools, "args: --no-tools");
  result = parse({"-nt", "hi"});
  check(result.options.no_tools, "args: -nt");
  result = parse({"--no-builtin-tools", "hi"});
  check(result.options.no_builtin_tools, "args: --no-builtin-tools");
  result = parse({"-nbt", "hi"});
  check(result.options.no_builtin_tools, "args: -nbt");
  result = parse({"--tools", "read,grep", "hi"});
  check(result.options.tool_allow.size() == 2 && result.options.tool_allow[1] == "grep",
        "args: --tools");
  result = parse({"-t", "read", "-xt", "bash", "hi"});
  check(result.options.tool_allow.size() == 1 && result.options.tool_exclude.size() == 1,
        "args: -t/-xt");
  result = parse({"--tool-execution", "sequential", "hi"});
  check(result.error.empty() && result.options.tool_execution_set &&
            result.options.tool_execution == "sequential",
        "args: --tool-execution sequential");
  result = parse({"--tool-execution=parallel", "hi"});
  check(result.error.empty() && result.options.tool_execution == "parallel",
        "args: --tool-execution=parallel");
  result = parse({"--tool-execution", "nope", "hi"});
  check(!result.error.empty(), "args: 非法 --tool-execution");
  result = parse({"--cache-retention", "short", "hi"});
  check(result.error.empty() && result.options.cache_retention_set &&
            result.options.cache_retention == "short",
        "args: --cache-retention");
  result = parse({"--cache-retention=long", "hi"});
  check(result.error.empty() && result.options.cache_retention == "long",
        "args: --cache-retention=long");
  result = parse({"--cache-retention", "forever", "hi"});
  check(!result.error.empty(), "args: 非法 --cache-retention");
  result = parse({"--cache-warming", "off", "hi"});
  check(result.error.empty() && result.options.cache_warming_set &&
            result.options.cache_warming == "off",
        "args: --cache-warming");
  result = parse({"--cache-warming=nope", "hi"});
  check(!result.error.empty(), "args: 非法 --cache-warming");
  result = parse({"--permission-mode", "ask", "hi"});
  check(result.error.empty() && result.options.permission_mode_set &&
            result.options.permission_mode == "ask",
        "args: --permission-mode");
  result = parse({"--permission-mode=deny", "hi"});
  check(result.error.empty() && result.options.permission_mode == "deny",
        "args: --permission-mode=deny");
  result = parse({"--permission-mode", "maybe", "hi"});
  check(!result.error.empty(), "args: 非法 --permission-mode");
  result = parse({"--sandbox", "workspace", "hi"});
  check(result.error.empty() && result.options.sandbox_set && result.options.sandbox == "workspace",
        "args: --sandbox");
  result = parse({"--sandbox=off", "hi"});
  check(result.error.empty() && result.options.sandbox == "off", "args: --sandbox=off");
  result = parse({"--sandbox", "chroot", "hi"});
  check(!result.error.empty(), "args: 非法 --sandbox");
  result = parse({"--agent-dir", "/tmp/pith", "--compat-pi", "--inherit-pi-resources", "hi"});
  check(result.error.empty() && result.options.agent_dir_set &&
            result.options.agent_dir == "/tmp/pith" && result.options.compat_pi &&
            result.options.inherit_pi_resources,
        "args: agent-dir/compat-pi/inherit");

  result = parse({"--models", "deepseek/*,*sonnet*", "hi"});
  check(result.options.models.size() == 2 && result.options.models[0] == "deepseek/*",
        "args: --models");

  result = parse({"-r"});
  check(result.error.empty() && result.options.resume, "args: -r");
  result = parse({"--resume"});
  check(result.error.empty() && result.options.resume, "args: --resume");
  result = parse({"--resume", "--session", "x"});
  check(!result.error.empty(), "args: --resume 与 --session 冲突");

  result = parse({"--session-id", "abc-123"});
  check(result.error.empty() && result.options.session_id == "abc-123", "args: --session-id");
  result = parse({"--name", "demo session"});
  check(result.error.empty() && result.options.session_name == "demo session" &&
            result.options.session_name_set,
        "args: --name");
  result = parse({"-n", "short"});
  check(result.options.session_name == "short", "args: -n");
  result = parse({"--session-id", "x", "--session", "y"});
  check(!result.error.empty(), "args: --session-id 与 --session 冲突");

  result = parse({"--export", "session.jsonl"});
  check(result.options.export_html && result.options.export_input == "session.jsonl",
        "args: --export");
  result = parse({"--export-html", "session.jsonl", "out.html"});
  check(result.options.export_html && result.options.prompt == "out.html", "args: --export-html");

  result = parse({"--tui-mode", "fullscreen"});
  check(result.error.empty() && result.options.tui_mode == "fullscreen" &&
            result.options.tui_mode_set,
        "args: --tui-mode");
  result = parse({"--tui-mode", "bad"});
  check(!result.error.empty(), "args: --tui-mode 校验");

  result = parse({"--extension", "a.json", "-e", "dir"});
  check(result.options.extension_paths.size() == 2, "args: --extension");
  result = parse({"--no-extensions"});
  check(!result.options.load_extensions, "args: --no-extensions");
  result = parse({"--theme", "a.json", "--use-theme", "custom"});
  check(result.options.theme_paths.size() == 1 && result.options.use_theme == "custom",
        "args: theme");
  result = parse({"--no-themes"});
  check(!result.options.load_themes, "args: --no-themes");
  result = parse({"--keybindings", "keys.json", "--no-keybindings"});
  check(result.options.keybinding_paths.size() == 1 && !result.options.load_keybindings,
        "args: keybindings");
}

void test_file_args_expand() {
  TempDir dir;
  {
    std::ofstream out(dir.path / "a.txt", std::ios::binary);
    out << "CONTENT-42\n";
  }
  {
    std::ofstream out(dir.path / "empty.txt", std::ios::binary);
  }
  {
    std::ofstream out(dir.path / "binary.bin", std::ios::binary);
    const char data[] = {'a', '\0', 'b'};
    out.write(data, sizeof(data));
  }
  {
    std::ofstream out(dir.path / "pixel.png", std::ios::binary);
    const char data[] = {'\x89', 'P', 'N', 'G', '\r', '\n', '\x1a', '\n', 'x'};
    out.write(data, sizeof(data));
  }

  auto expanded = pi::config::expand_file_args({"a.txt", "empty.txt"}, dir.path);
  check(expanded.has_value(), "file: 展开成功");
  if (expanded.has_value()) {
    check(expanded->text.find("<file name=\"") != std::string::npos, "file: 带 file 标签");
    check(expanded->text.find("CONTENT-42") != std::string::npos, "file: 包含内容");
    check(expanded->text.find("empty.txt") == std::string::npos, "file: 跳过空文件");
    check(expanded->images.empty(), "file: 文本无图片");
  }

  expanded = pi::config::expand_file_args({"pixel.png"}, dir.path);
  check(expanded.has_value() && expanded->images.size() == 1 &&
            expanded->images[0].mime == "image/png" && !expanded->images[0].base64.empty(),
        "file: 图片附件");

  expanded = pi::config::expand_file_args({"missing.txt"}, dir.path);
  check(!expanded.has_value() && expanded.error().message.find("不存在") != std::string::npos,
        "file: 缺失文件报错");

  expanded = pi::config::expand_file_args({"binary.bin"}, dir.path);
  check(!expanded.has_value() && expanded.error().message.find("二进制") != std::string::npos,
        "file: 拒绝二进制");
}

void test_tool_filter() {
  using pi::config::split_tool_list;
  using pi::config::ToolFilter;
  using pi::base::glob_match;

  check(glob_match("read", "read"), "filter: 精确匹配");
  check(!glob_match("read", "write"), "filter: 不匹配");
  check(glob_match("*", "bash"), "filter: *");
  check(glob_match("mcp__*", "mcp__fake__echo"), "filter: 前缀通配");
  check(glob_match("?ash", "bash"), "filter: ?");
  const auto list = split_tool_list(" read, grep , , find ");
  check(list.size() == 3 && list[0] == "read" && list[2] == "find", "filter: 拆分列表");

  ToolFilter filter;
  check(filter.allowed("read") && filter.allowed("mcp__x__y"), "filter: 默认全开");

  filter.no_tools = true;
  check(!filter.allowed("read") && !filter.allowed("mcp__x__y"), "filter: no-tools");

  filter = ToolFilter{};
  filter.no_builtin_tools = true;
  check(!filter.allowed("read") && filter.allowed("mcp__x__y"), "filter: no-builtin-tools");
  check(filter.allowed("tool_search"), "filter: no-builtin 保留 tool_search");
  check(filter.allowed("list_mcp_resources"), "filter: no-builtin 保留 MCP 资源工具");
  check(filter.allowed("fake_echo"), "filter: no-builtin 保留插件/扩展工具");

  filter = ToolFilter{};
  filter.allow = {"read", "grep"};
  check(filter.allowed("read") && filter.allowed("grep"), "filter: 白名单内");
  check(!filter.allowed("bash"), "filter: 白名单外");
  check(filter.allowed("mcp__x__y"), "filter: 白名单默认保留 MCP");
  check(!filter.allowed("fake_echo"), "filter: 显式白名单排除插件工具");
  check(!filter.allowed("tool_search"), "filter: 显式白名单排除 tool_search");

  filter.allow = {"mcp__fake__*"};
  check(!filter.allowed("read") && filter.allowed("mcp__fake__echo"), "filter: 显式 MCP 白名单");
  check(filter.explicitly_allowed("mcp__fake__echo") && !filter.explicitly_allowed("read"),
        "filter: 显式选择 MCP");

  filter.allow = {"-bash"};
  check(!filter.explicitly_allowed("bash"), "filter: 负条目不算显式选择");

  filter = ToolFilter{};
  filter.allow = {"+read", "-bash"};
  check(filter.allowed("read") && !filter.allowed("bash") && filter.allowed("edit"),
        "filter: +/- 增删");

  filter.no_tools = true;
  filter.allow = {"+read"};
  check(filter.allowed("read") && !filter.allowed("edit"), "filter: no-tools + +read");

  filter = ToolFilter{};
  filter.exclude = {"bash", "mcp__*"};
  check(!filter.allowed("bash") && !filter.allowed("mcp__x__y") && filter.allowed("read"),
        "filter: 黑名单");
}

void test_arg_errors() {
  check(!parse({"--nope"}).error.empty(), "args: 未知选项报错");
  check(!parse({"--mode"}).error.empty(), "args: 缺值报错");
  check(!parse({"--mode", "xml", "hi"}).error.empty(), "args: 非法 mode");
  check(!parse({"--api", "azure", "hi"}).error.empty(), "args: 非法 api");
  check(!parse({"--max-turns", "abc", "hi"}).error.empty(), "args: 非法 max-turns");
  check(parse({"--max-turns", "0", "hi"}).options.max_turns == 0, "args: 零 max-turns 不限");
  check(!parse({"--max-turns", "-1", "hi"}).error.empty(), "args: 负 max-turns");
  check(!parse({"-c", "--session", "/tmp/a", "hi"}).error.empty(),
        "args: continue 与 session 互斥");
}

void test_session_refs() {
  TempDir root;
  const auto session_dir = root.path / "sessions";
  const auto cwd = root.path / "work";
  std::filesystem::create_directories(session_dir);
  const auto path = session_dir / "--work--" / "2026-11-14T00-00-00-000Z_abc123.jsonl";
  std::filesystem::create_directories(path.parent_path());

  auto session = pi::session::Session::create(path, pi::fs::to_utf8(cwd));
  session.append_message(pi::session::Json{
      {"role", "user"},
      {"content", pi::session::Json::array({pi::session::Json{{"type", "text"}, {"text", "hi"}}})},
      {"timestamp", 1}});
  const std::string id = session.header().id;

  const auto by_id = pi::config::resolve_session_reference(session_dir, cwd, id);
  check(by_id && *by_id == path, "paths: 按 session id 解析");

  const auto by_name = pi::config::resolve_session_reference(session_dir, cwd, "abc123");
  check(by_name && *by_name == path, "paths: 按文件名子串解析");

  const auto missing = pi::config::resolve_session_reference(session_dir, cwd, "nope");
  check(!missing && !missing.error().message.empty(), "paths: 找不到会话");

  const auto forked = root.path / "forked.jsonl";
  pi::config::fork_session(path, forked, pi::fs::to_utf8((root.path / "other")));
  auto loaded = pi::session::Session::load(forked);
  check(loaded.header().id != id, "paths: fork 新 id");
  check(loaded.header().cwd == pi::fs::to_generic_utf8((root.path / "other")),
        "paths: fork 新 cwd");
  check(loaded.entries().size() == session.entries().size(), "paths: fork 复制 entry");
}

void test_agent_paths() {
  const char* old_pith = std::getenv("PITH_AGENT_DIR");
  const char* old_pi = std::getenv("PI_CODING_AGENT_DIR");
  const std::string saved_pith = old_pith == nullptr ? "" : old_pith;
  const std::string saved_pi = old_pi == nullptr ? "" : old_pi;
  pi::platform::set_env("PITH_AGENT_DIR", "/tmp/pith-agent-test");
  pi::platform::set_env("PI_CODING_AGENT_DIR", "/tmp/pi-agent-test");
  check(pi::config::default_agent_dir() == "/tmp/pith-agent-test", "paths: PITH_AGENT_DIR");
  check(pi::config::default_session_dir() == "/tmp/pith-agent-test/sessions",
        "paths: session dir 跟随 agent");
  check(pi::config::pi_agent_dir() == "/tmp/pi-agent-test", "paths: pi agent dir");
  pi::platform::unset_env("PITH_AGENT_DIR");
  const auto home = std::getenv("HOME");
  if (home != nullptr && *home != '\0') {
    check(pi::config::default_agent_dir() == std::filesystem::path{home} / ".pith",
          "paths: 默认 ~/.pith");
  }
  if (old_pith != nullptr) {
    pi::platform::set_env("PITH_AGENT_DIR", saved_pith.c_str());
  } else {
    pi::platform::unset_env("PITH_AGENT_DIR");
  }
  if (old_pi != nullptr) {
    pi::platform::set_env("PI_CODING_AGENT_DIR", saved_pi.c_str());
  } else {
    pi::platform::unset_env("PI_CODING_AGENT_DIR");
  }
}

void test_paths() {
  check(pi::config::encode_cwd("/home/freeze/Codes/pith") == "--home-freeze-Codes-pith--",
        "paths: cwd 编码");
#if defined(_WIN32)
  // Windows 的 "/" 是当前盘根目录（如 C:\），编码会带盘符。
  const std::string root_code = pi::config::encode_cwd("/");
  check(root_code.starts_with("--") && root_code.ends_with("--") &&
            root_code.find(':') == std::string::npos,
        "paths: 根目录编码");
#else
  check(pi::config::encode_cwd("/") == "----", "paths: 根目录编码");
#endif

  TempDir dir;
  const auto code = pi::config::encode_cwd("/tmp/example");
  check(code == "--tmp-example--", "paths: 示例编码");

  const auto new_path = pi::config::new_session_path(dir.path, "/tmp/example");
  check(new_path.parent_path() == dir.path / code, "paths: 会话目录");
  check(new_path.extension() == ".jsonl", "paths: 扩展名");

  const std::string name = pi::fs::to_utf8(new_path.filename());
  check(name.size() > 45, "paths: 文件名长度");
  check(name.find('_') != std::string::npos, "paths: 时间戳与 id 分隔");
  check(name.find(':') == std::string::npos, "paths: 文件名不含冒号");

  // latest_session：按文件名排序取最后一个
  const auto cwd = std::filesystem::path{"/tmp/example"};
  const auto session_dir = dir.path / code;
  std::filesystem::create_directories(session_dir);

  auto write_empty = [&](const std::string& file) {
    std::ofstream out(session_dir / file, std::ios::binary);
    out << "";
  };
  write_empty("2026-01-01T00-00-00-000Z_aaa.jsonl");
  write_empty("2026-02-01T00-00-00-000Z_bbb.jsonl");
  write_empty("ignore.txt");

  const auto all = pi::config::list_sessions(dir.path, cwd);
  check(all.size() == 2, "paths: list_sessions 过滤扩展名");
  check(all.back().filename() == "2026-02-01T00-00-00-000Z_bbb.jsonl", "paths: 排序与最新会话");

  const auto latest = pi::config::latest_session(dir.path, cwd);
  check(latest.has_value() && latest->filename() == "2026-02-01T00-00-00-000Z_bbb.jsonl",
        "paths: latest_session");

  check(!pi::config::latest_session(dir.path, "/tmp/other").has_value(), "paths: 无会话目录返回空");
}

void write_text(const std::filesystem::path& path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out << text;
}

int run_sign_args(std::vector<std::string> args) {
  std::vector<char*> argv;
  for (auto& arg : args) {
    argv.push_back(arg.data());
  }
  return pi::cli::run_sign_command(static_cast<int>(argv.size()), argv.data());
}

void test_sign_cli() {
  TempDir dir;
  const auto artifact = dir.path / "artifact.tar.gz";
  {
    std::ofstream out(artifact, std::ios::binary);
    out << "release bytes";
  }
  const auto key_path = dir.path / "key.json";
  auto key = pi::plugin::generate_key_file(key_path, "release-test");
  check(static_cast<bool>(key), "sign: 生成密钥");

  const auto sig = dir.path / "artifact.sig.json";
  check(run_sign_args({"sign", pi::fs::to_utf8(artifact), "--key", pi::fs::to_utf8(key_path), "--out",
                       pi::fs::to_utf8(sig)}) == 0,
        "sign: 签名");
  check(std::filesystem::exists(sig), "sign: 签名文件");

  check(run_sign_args({"verify", pi::fs::to_utf8(artifact), "--sig", pi::fs::to_utf8(sig), "--key",
                       pi::fs::to_utf8(key_path)}) == 0,
        "sign: 验签");

  // .pub 文件（仅 base64 公钥）也应可作为可信密钥。
  const auto pub_path = dir.path / "release.pub";
  {
    std::ofstream out(pub_path, std::ios::binary);
    out << key->public_key << "\n";
  }
  check(run_sign_args({"verify", pi::fs::to_utf8(artifact), "--sig", pi::fs::to_utf8(sig), "--key",
                       pi::fs::to_utf8(pub_path)}) == 0,
        "sign: .pub 公钥验签");

  {
    std::ofstream out(artifact, std::ios::binary | std::ios::app);
    out << "tampered";
  }
  check(run_sign_args({"verify", pi::fs::to_utf8(artifact), "--sig", pi::fs::to_utf8(sig), "--key",
                       pi::fs::to_utf8(key_path)}) != 0,
        "sign: 篡改检测");

  check(run_sign_args({"verify", pi::fs::to_utf8(artifact), "--sig", pi::fs::to_utf8(sig)}) != 0,
        "sign: 缺少可信公钥拒绝");
}

void test_doctor() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  std::filesystem::create_directories(agent / "sessions");
  auto report = pi::cli::collect_doctor(dir.path, agent);
  check(report.errors == 0, "doctor: 空环境无 error");
  check(report.text.find("[models]") != std::string::npos, "doctor: 模型段");
  check(report.text.find("summary:") != std::string::npos, "doctor: 汇总");
  check(report.json["sections"].size() >= 6, "doctor: json 段");

  const auto native = agent / "plugins" / "native-demo" / "pith-plugin.json";
  std::filesystem::create_directories(native.parent_path());
  {
    std::ofstream out(native, std::ios::binary);
    out << R"({"name":"native-demo","version":"1.0.0","apiVersion":1,"library":"/tmp/libdemo.so","sha256":")"
        << std::string(64, '0') << "\"}";
  }
  report = pi::cli::collect_doctor(dir.path, agent);
  check(report.errors >= 1, "doctor: native 未签名报错");
  check(report.text.find("native 插件未通过验签") != std::string::npos,
        "doctor: native 错误文本");

  const char* old = std::getenv("PITH_AGENT_DIR");
  std::string saved = old == nullptr ? "" : old;
  pi::platform::set_env("PITH_AGENT_DIR", pi::fs::to_utf8(agent).c_str());
  std::vector<std::string> doctor_args{"doctor", "--strict"};
  std::vector<char*> doctor_argv;
  for (auto& arg : doctor_args) {
    doctor_argv.push_back(arg.data());
  }
  check(pi::cli::run_doctor_command(static_cast<int>(doctor_argv.size()),
                                    doctor_argv.data()) == 1,
        "doctor: strict 退出码");

  // error 不带 --strict 也应失败；warning 只在 --strict 下失败。
  std::vector<char*> plain_argv{doctor_argv[0]};
  check(pi::cli::run_doctor_command(1, plain_argv.data()) == 1,
        "doctor: error 默认退出码");

  std::filesystem::remove_all(native.parent_path());
  const auto process_plugin = agent / "plugins" / "process-demo" / "pith-plugin.json";
  std::filesystem::create_directories(process_plugin.parent_path());
  {
    std::ofstream out(process_plugin, std::ios::binary);
    out << R"({"name":"process-demo","version":"1.0.0","apiVersion":1,"command":"/bin/true"})";
  }
  report = pi::cli::collect_doctor(dir.path, agent);
  check(report.errors == 0 && report.warnings >= 1, "doctor: 未签名进程插件仅 warning");
  check(pi::cli::run_doctor_command(1, plain_argv.data()) == 0,
        "doctor: warning 默认不失败");
  check(pi::cli::run_doctor_command(static_cast<int>(doctor_argv.size()),
                                    doctor_argv.data()) == 1,
        "doctor: warning 在 strict 下失败");

  // --fix：创建缺失目录，重复执行无动作。
  TempDir fix_dir;
  const auto fix_agent = fix_dir.path / "agent";
  auto fixes = pi::cli::apply_doctor_fixes(fix_dir.path, fix_agent);
  check(fixes.size() == 2, "doctor fix: 首次创建两个目录");
  check(std::filesystem::is_directory(fix_agent) &&
            std::filesystem::is_directory(fix_agent / "sessions"),
        "doctor fix: 目录存在");
  check(pi::cli::apply_doctor_fixes(fix_dir.path, fix_agent).empty(),
        "doctor fix: 重复执行无动作");

  // --init-settings：仅创建缺失的 settings.json，且不覆盖已有文件。
  auto settings_fixes = pi::cli::apply_doctor_fixes(fix_dir.path, fix_agent, true);
  check(settings_fixes.size() == 1 &&
            settings_fixes[0].find("settings template") != std::string::npos,
        "doctor fix: 创建设置模板");
  const auto loaded = pi::context::load_settings(fix_agent);
  check(loaded.loaded && loaded.default_model == "deepseek-flash",
        "doctor fix: 设置模板可加载");
  check(pi::cli::apply_doctor_fixes(fix_dir.path, fix_agent, true).empty(),
        "doctor fix: 已有设置不覆盖");
  {
    std::ofstream out(fix_agent / "settings.json", std::ios::binary | std::ios::trunc);
    out << R"({"defaultModel":"custom-model"})";
  }
  check(pi::cli::apply_doctor_fixes(fix_dir.path, fix_agent, true).empty(),
        "doctor fix: 自定义设置保持不变");
  const auto custom = pi::context::load_settings(fix_agent);
  check(custom.default_model == "custom-model", "doctor fix: 自定义设置生效");

  // --fix-trust：损坏的信任库备份后重建；有效文件不动。
  {
    std::ofstream out(fix_agent / "plugin-keys.json", std::ios::binary | std::ios::trunc);
    out << "{broken";
  }
  auto trust_fixes = pi::cli::apply_doctor_fixes(fix_dir.path, fix_agent, false, true);
  check(trust_fixes.size() == 1 &&
            trust_fixes[0].find("rebuilt plugin trust store") != std::string::npos,
        "doctor fix: 重建损坏信任库");
  bool backup_found = false;
  for (const auto& entry : std::filesystem::directory_iterator(fix_agent)) {
    if (pi::fs::to_utf8(entry.path().filename()).find("plugin-keys.json.bak-") == 0) {
      backup_found = true;
    }
  }
  check(backup_found, "doctor fix: 信任库备份存在");
  {
    std::ifstream in(fix_agent / "plugin-keys.json");
    pi::Json root;
    try {
      root = pi::Json::parse(in);
    } catch (const std::exception&) {
      root = pi::Json::object();
    }
    check(root.contains("keys"), "doctor fix: 信任库重建为合法 JSON");
  }
  check(pi::cli::apply_doctor_fixes(fix_dir.path, fix_agent, false, true).empty(),
        "doctor fix: 有效信任库不重复修复");

  // --fix-settings：损坏 settings.json 备份后重建；有效文件不动。
  {
    TempDir broken_dir;
    const auto broken_agent = broken_dir.path / "agent";
    std::filesystem::create_directories(broken_agent / "sessions");
    {
      std::ofstream out(broken_agent / "settings.json", std::ios::binary | std::ios::trunc);
      out << "{broken";
    }
    const auto broken_report = pi::cli::collect_doctor(broken_dir.path, broken_agent);
    check(broken_report.errors >= 1 &&
              broken_report.text.find("settings.json 解析失败") != std::string::npos,
          "doctor fix: 检测损坏 settings");
    auto settings_fix =
        pi::cli::apply_doctor_fixes(broken_dir.path, broken_agent, false, false, true);
    check(settings_fix.size() == 2, "doctor fix: 备份并重建 settings");
    const auto repaired = pi::context::load_settings(broken_agent);
    check(repaired.loaded && repaired.default_model == "deepseek-flash",
          "doctor fix: 重建 settings 可加载");
    check(pi::cli::apply_doctor_fixes(broken_dir.path, broken_agent, false, false, true).empty(),
          "doctor fix: 有效 settings 不重复修复");
  }

  // --fix-all：目录 + 损坏 settings/信任库一次修复。
  {
    TempDir all_dir;
    const auto all_agent = all_dir.path / "agent";
    std::filesystem::create_directories(all_agent);
    {
      std::ofstream out(all_agent / "settings.json", std::ios::binary | std::ios::trunc);
      out << "{broken";
    }
    {
      std::ofstream out(all_agent / "plugin-keys.json", std::ios::binary | std::ios::trunc);
      out << "{broken";
    }
    std::string saved_all = std::getenv("PITH_AGENT_DIR") == nullptr
                                ? ""
                                : std::getenv("PITH_AGENT_DIR");
    pi::platform::set_env("PITH_AGENT_DIR", pi::fs::to_utf8(all_agent).c_str());
    std::vector<std::string> all_args{"doctor", "--fix-all"};
    std::vector<char*> all_argv;
    for (auto& arg : all_args) {
      all_argv.push_back(arg.data());
    }
    check(pi::cli::run_doctor_command(static_cast<int>(all_argv.size()), all_argv.data()) == 0,
          "doctor fix: --fix-all 退出码");
    if (saved_all.empty()) {
      pi::platform::unset_env("PITH_AGENT_DIR");
    } else {
      pi::platform::set_env("PITH_AGENT_DIR", saved_all.c_str());
    }
    check(std::filesystem::is_directory(all_agent / "sessions") &&
              pi::context::load_settings(all_agent).loaded,
          "doctor fix: --fix-all 修复目录与设置");
    int backups = 0;
    for (const auto& entry : std::filesystem::directory_iterator(all_agent)) {
      if (pi::fs::to_utf8(entry.path().filename()).find(".bak-") != std::string::npos) {
        ++backups;
      }
    }
    check(backups >= 2, "doctor fix: --fix-all 保留备份");
  }

  std::vector<std::string> bad_args{"doctor", "--init-settings"};
  std::vector<char*> bad_argv;
  for (auto& arg : bad_args) {
    bad_argv.push_back(arg.data());
  }
  check(pi::cli::run_doctor_command(static_cast<int>(bad_argv.size()), bad_argv.data()) == 2,
        "doctor fix: --init-settings 必须配合 --fix");
  std::vector<std::string> bad_trust{"doctor", "--fix-trust"};
  std::vector<char*> bad_trust_argv;
  for (auto& arg : bad_trust) {
    bad_trust_argv.push_back(arg.data());
  }
  check(pi::cli::run_doctor_command(static_cast<int>(bad_trust_argv.size()),
                                    bad_trust_argv.data()) == 2,
        "doctor fix: --fix-trust 必须配合 --fix");
  std::vector<std::string> bad_settings{"doctor", "--fix-settings"};
  std::vector<char*> bad_settings_argv;
  for (auto& arg : bad_settings) {
    bad_settings_argv.push_back(arg.data());
  }
  check(pi::cli::run_doctor_command(static_cast<int>(bad_settings_argv.size()),
                                    bad_settings_argv.data()) == 2,
        "doctor fix: --fix-settings 必须配合 --fix");

  TempDir cmd_dir;
  std::string saved_agent = std::getenv("PITH_AGENT_DIR") == nullptr
                                ? ""
                                : std::getenv("PITH_AGENT_DIR");
  const auto cmd_agent = cmd_dir.path / "agent";
  pi::platform::set_env("PITH_AGENT_DIR", pi::fs::to_utf8(cmd_agent).c_str());
  std::vector<std::string> fix_args{"doctor", "--fix"};
  std::vector<char*> fix_argv;
  for (auto& arg : fix_args) {
    fix_argv.push_back(arg.data());
  }
  check(pi::cli::run_doctor_command(static_cast<int>(fix_argv.size()), fix_argv.data()) == 0,
        "doctor fix: 命令退出码");
  check(std::filesystem::is_directory(cmd_agent / "sessions"), "doctor fix: 命令创建目录");
  if (saved_agent.empty()) {
    pi::platform::unset_env("PITH_AGENT_DIR");
  } else {
    pi::platform::set_env("PITH_AGENT_DIR", saved_agent.c_str());
  }
  if (saved.empty()) {
    pi::platform::unset_env("PITH_AGENT_DIR");
  } else {
    pi::platform::set_env("PITH_AGENT_DIR", saved.c_str());
  }
}

void test_migrate() {
  TempDir dir;
  const auto source = dir.path / "pi";
  const auto dest = dir.path / "pith";
  write_text(source / "settings.json", "{}");
  write_text(source / "auth.json", "{\"secret\":true}");
  write_text(source / "skills" / "demo" / "SKILL.md", "---\nname: demo\n---\nbody\n");
  write_text(source / "extensions" / "x" / "extension.json", "{}");
  write_text(source / "sessions" / "s.jsonl", "{}\n");
  write_text(source / "prompts" / "local.md", "Local prompt.\n");
  write_text(dir.path / "outside-prompt.md", "Outside prompt.\n");
  std::error_code link_ec;
  std::filesystem::create_symlink(dir.path / "outside-prompt.md", source / "prompts" / "link.md",
                                  link_ec);

  auto run_migrate = [&](std::vector<std::string> args) {
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>("migrate"));
    for (auto& arg : args) {
      argv.push_back(arg.data());
    }
    return pi::cli::run_migrate_command(static_cast<int>(argv.size()), argv.data());
  };

  check(run_migrate({"--from", pi::fs::to_utf8(source), "--dest", pi::fs::to_utf8(dest), "--all"}) == 0,
        "migrate: dry-run 成功");
  check(!std::filesystem::exists(dest / "settings.json"), "migrate: dry-run 不写盘");

  check(run_migrate({"--from", pi::fs::to_utf8(source), "--dest", pi::fs::to_utf8(dest), "--all", "--apply"}) == 0,
        "migrate: apply 成功");
  check(std::filesystem::exists(dest / "settings.json"), "migrate: settings 复制");
  check(std::filesystem::exists(dest / "skills" / "demo" / "SKILL.md"), "migrate: skills 复制");
  check(std::filesystem::exists(dest / "prompts" / "local.md"), "migrate: prompts 复制");
  if (!link_ec) {
    check(std::filesystem::exists(dest / "prompts" / "link.md"), "migrate: symlink 内容复制");
    check(!std::filesystem::exists(dir.path / "prompts"), "migrate: symlink 不写出目标目录");
  }
  check(!std::filesystem::exists(dest / "auth.json"), "migrate: auth 默认不复制");
  check(!std::filesystem::exists(dest / "extensions"), "migrate: extensions 跳过");
  check(!std::filesystem::exists(dest / "sessions"), "migrate: sessions 默认不复制");

  check(run_migrate({"--from", pi::fs::to_utf8(source), "--dest", pi::fs::to_utf8(dest), "--auth", "--sessions",
                     "--apply"}) == 0,
        "migrate: opt-in 成功");
  check(std::filesystem::exists(dest / "auth.json"), "migrate: auth opt-in");
  const auto auth_perms = std::filesystem::status(dest / "auth.json").permissions();
#if !defined(_WIN32)
  check((auth_perms & std::filesystem::perms::owner_read) != std::filesystem::perms::none &&
            (auth_perms & std::filesystem::perms::group_read) == std::filesystem::perms::none,
        "migrate: auth 权限 0600");
#else
  (void)auth_perms; // Windows 依赖用户目录 ACL，不设置 POSIX 位
#endif
  check(std::filesystem::exists(dest / "sessions" / "s.jsonl"), "migrate: sessions opt-in");

  check(run_migrate({"--from", pi::fs::to_utf8(source), "--dest", pi::fs::to_utf8(dest), "--all"}) == 0,
        "migrate: 重复 dry-run 成功");
}

void test_help() {
  const auto text = pi::cli::help_text();
  check(text.find("--mode") != std::string::npos, "help: 包含 --mode");
  check(text.find("--session") != std::string::npos, "help: 包含 --session");
  check(text.find("命令:") != std::string::npos, "help: 包含命令列表");
  check(text.find("pith doctor") != std::string::npos, "help: 包含 doctor");
  check(text.find("示例:") != std::string::npos, "help: 包含示例");
  check(text.find("环境变量:") != std::string::npos, "help: 包含环境变量");
  check(text.find("内置工具:") != std::string::npos, "help: 包含内置工具");
  check(text.find("-v, --version") != std::string::npos, "help: 包含 -v");

  const auto version = parse({"-v"});
  check(version.error.empty() && version.options.version, "help: -v 解析");
}

void test_subcommand_help() {
  const auto run = [](std::vector<std::string> args, auto&& fn) {
    std::vector<char*> argv;
    for (auto& arg : args) {
      argv.push_back(arg.data());
    }
    return fn(static_cast<int>(argv.size()), argv.data());
  };
  check(run({"doctor", "--help"}, pi::cli::run_doctor_command) == 0,
        "help: doctor --help");
  check(run({"sign", "--help"}, pi::cli::run_sign_command) == 0, "help: sign --help");
  check(run({"verify", "--help"}, pi::cli::run_sign_command) == 0, "help: verify --help");
}

void test_subcommand_prefix() {
  const auto check_prefix = [](std::vector<std::string> args) {
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>("pith"));
    for (auto& arg : args) {
      argv.push_back(arg.data());
    }
    return pi::cli::check_subcommand_prefix(static_cast<int>(argv.size()), argv.data());
  };

  check(check_prefix({"mcp", "list"}).empty(), "prefix: 子命令在首位");
  check(check_prefix({"--agent-dir", "x", "mcp", "list"}).empty(),
        "prefix: --agent-dir 允许前置");
  check(check_prefix({"--agent-dir=x", "mcp", "list"}).empty(),
        "prefix: --agent-dir= 允许前置");
  check(check_prefix({"--model", "deepseek", "mcp", "list"}).find("mcp") != std::string::npos,
        "prefix: 其他 flag 前置报错");
  check(check_prefix({"--no-mcp", "mcp", "list"}).find("--no-mcp") != std::string::npos,
        "prefix: 布尔 flag 前置报错");
  check(check_prefix({"-p", "hello", "mcp", "list"}).empty(),
        "prefix: 显式 print 不误判");
  check(check_prefix({"hello", "mcp"}).empty(), "prefix: prompt 中的子命令词不误判");
  check(check_prefix({"mcp", "--model", "deepseek"}).empty(),
        "prefix: 子命令后的选项正常");
}

void test_update_check() {
  check(pi::cli::version_newer("0.1.16", "0.1.15"), "update: 补丁版本更新");
  check(pi::cli::version_newer("v0.2.0", "0.1.99"), "update: v 前缀与次版本");
  check(pi::cli::version_newer("0.1.16-rc1", "0.1.15"), "update: 预发布后缀按正式版本比较");
  check(!pi::cli::version_newer("0.1.15", "0.1.15"), "update: 同版本不算更新");
  check(!pi::cli::version_newer("0.1.15-rc1", "0.1.15"), "update: 同版本预发布不算更新");
  check(pi::cli::current_platform_tag().find('-') != std::string::npos,
        "update: 平台标签含分隔符");

  const Json custom = Json::parse(
      R"({"version":"0.1.16","url":"https://example.com/pith.tar.gz","sha256":"abc","notes":"fix"})");
  const auto info = pi::cli::parse_release_json(custom, "linux-x86_64");
  check(info.has_value() && info->version == "0.1.16", "update: 自定义版本");
  check(info && info->url == "https://example.com/pith.tar.gz", "update: 自定义 url");
  check(info && info->sha256 == "abc" && info->notes == "fix", "update: 自定义摘要与说明");

  const Json release = Json::parse(R"({
    "tag_name": "v0.1.16",
    "body": "release notes",
    "assets": [
      {"name": "pith-0.1.16-darwin-arm64.tar.gz",
       "browser_download_url": "https://example.com/mac.tar.gz",
       "digest": "sha256:mac"},
      {"name": "pith-0.1.16-linux-x86_64.tar.gz",
       "browser_download_url": "https://example.com/linux.tar.gz",
       "digest": "sha256:linux"}
    ]
  })");
  const auto matched = pi::cli::parse_release_json(release, "linux-x86_64");
  check(matched.has_value() && matched->version == "0.1.16", "update: release tag");
  check(matched && matched->url == "https://example.com/linux.tar.gz",
        "update: 按平台匹配 asset");
  check(matched && matched->sha256 == "linux", "update: asset digest");
  check(matched && matched->notes == "release notes", "update: release body");

  check(!pi::cli::parse_release_json(Json{{"assets", Json::array()}}, "linux-x86_64").has_value(),
        "update: 缺少版本返回空");
}

} // namespace

int main() {
  test_basic_args();
  test_arg_errors();
  test_paths();
  test_agent_paths();
  test_session_refs();
  test_thinking_and_files();
  test_file_args_expand();
  test_tool_filter();
  test_help();
  test_subcommand_help();
  test_subcommand_prefix();
  test_migrate();
  test_sign_cli();
  test_doctor();
  test_update_check();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("cli: all checks passed");
  return 0;
}
