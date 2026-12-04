#include "agent/loop.hpp"
#include "platform/process.hpp"
#include "base/fs.hpp"
#include "context/prompt.hpp"
#include "context/settings.hpp"
#include "context/transcript.hpp"
#include "provider/types.hpp"
#include "session/store.hpp"
#include "tool/builtin.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

using pi::agent::Json;
using pi::context::ContextFile;
using pi::context::Prompt;
using pi::context::PromptOptions;
using pi::context::ToolInfo;

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-context-test-" + pi::session::generate_entry_id());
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

std::vector<Json> read_lines(const std::filesystem::path& path) {
  std::vector<Json> out;
  std::ifstream in(path, std::ios::binary);
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty()) {
      out.push_back(Json::parse(line));
    }
  }
  return out;
}

std::vector<pi::provider::ToolSpec> builtin_specs() {
  pi::agent::ToolRegistry registry;
  pi::tool::register_builtin_tools(registry);
  return registry.specs();
}

const Json* find_entry(const std::vector<Json>& entries, std::string_view type) {
  for (const auto& entry : entries) {
    if (entry.value("type", "") == type) {
      return &entry;
    }
  }
  return nullptr;
}

void test_prompt_build() {
  TempDir root;
  const auto agent_dir = root.path / "agent";
  const auto project = root.path / "project";
  const auto cwd = project / "sub";

  write_file(agent_dir / "AGENTS.md", "global instruction\n");
  write_file(project / "AGENTS.md", "project instruction\n");
  write_file(project / "AGENTS.override.md", "project override\n");
  write_file(cwd / "CLAUDE.md", "sub instruction\n");

  PromptOptions options;
  options.cwd = cwd;
  options.agent_dir = agent_dir;
  options.tools = pi::context::tool_infos(builtin_specs());

  const Prompt prompt = pi::context::build_prompt(options);
  check(prompt.context_files.size() == 3, "context: 加载 agent + 父目录 + cwd");
  if (prompt.context_files.size() == 3) {
    check(prompt.context_files[0].content == "global instruction\n", "context: agent 目录优先");
    check(prompt.context_files[1].content == "project override\n",
          "context: override 覆盖 AGENTS.md");
    check(prompt.context_files[2].content == "sub instruction\n", "context: cwd 最后加载");
  }

  const std::string rendered = prompt.render();
  check(rendered.find("<tools>") != std::string::npos, "prompt: tools section");
  check(rendered.find("- read: Read file contents") != std::string::npos, "prompt: 工具摘要");
  check(rendered.find("<rules>") != std::string::npos, "prompt: rules section");
  check(rendered.find("Use read to examine files") != std::string::npos, "prompt: read 规则");
  check(rendered.find("<project_context>") != std::string::npos, "prompt: 项目上下文");
  check(rendered.find("global instruction") != std::string::npos, "prompt: 全局指令");
  check(rendered.find("<cwd>") != std::string::npos, "prompt: cwd section");
  check(rendered.find(pi::fs::to_utf8(cwd)) != std::string::npos, "prompt: cwd 内容");
  check(prompt.find("addendum") == nullptr, "prompt: 默认无 addendum");

  PromptOptions custom = options;
  custom.custom_prompt = "CUSTOM PREAMBLE";
  custom.append_system = "EXTRA RULE";
  const Prompt custom_prompt = pi::context::build_prompt(custom);
  check(custom_prompt.sections.front().second == "CUSTOM PREAMBLE", "prompt: 自定义 preamble");
  const std::string* addendum = custom_prompt.find("addendum");
  check(addendum != nullptr && addendum->find("EXTRA RULE") != std::string::npos,
        "prompt: append_system");

  PromptOptions no_files = options;
  no_files.load_context_files = false;
  const Prompt bare = pi::context::build_prompt(no_files);
  check(bare.context_files.empty(), "prompt: 可关闭上下文文件");
  check(bare.find("project_context") == nullptr, "prompt: 无 project_context");

  const std::vector<ToolInfo> infos = pi::context::tool_infos(builtin_specs());
  check(infos.size() == 7, "tools: 七个内置工具");
  bool has_edit_guideline = false;
  for (const auto& info : infos) {
    if (info.name == "edit" && !info.guidelines.empty()) {
      has_edit_guideline = true;
    }
  }
  check(has_edit_guideline, "tools: edit 规则");
}

void test_session_entries() {
  TempDir dir;
  const auto path = dir.path / "s.jsonl";
  auto session = pi::session::Session::create(path, pi::fs::to_utf8(dir.path));

  PromptOptions options;
  options.cwd = dir.path;
  options.agent_dir = dir.path / "agent";
  options.load_context_files = false;
  options.tools = pi::context::tool_infos(builtin_specs());
  const Prompt prompt = pi::context::build_prompt(options);
  const auto specs = builtin_specs();

  pi::context::ensure_selection(session, "deepseek", "deepseek-flash", "high");
  pi::context::ensure_system_prompt(session, prompt, specs);

  auto entries = read_lines(path);
  check(entries.size() == 4, "transcript: header + model + thinking + system");
  if (entries.size() == 4) {
    check(entries[1].value("type", "") == "model_change", "transcript: model_change 顺序");
    check(entries[1].value("provider", "") == "deepseek", "transcript: provider");
    check(entries[1].value("modelId", "") == "deepseek-flash", "transcript: modelId");
    check(entries[2].value("type", "") == "thinking_level_change", "transcript: thinking 顺序");
    check(entries[2].value("thinkingLevel", "") == "high", "transcript: thinking level");

    const auto& message = entries[3]["message"];
    check(entries[3].value("type", "") == "message", "transcript: system 是 message");
    check(message.value("role", "") == "system", "transcript: role=system");
    check(message.value("content", "x").empty(), "transcript: content 为空");
    check(message["sections"].is_object(), "transcript: sections");
    check(message["sections"].contains("preamble"), "transcript: preamble section");
    check(message["sections"].contains("tools"), "transcript: tools section");
    check(message["sections"].contains("rules"), "transcript: rules section");
    check(message["sections"].contains("cwd"), "transcript: cwd section");
    check(message["toolsAdded"].size() == 7, "transcript: toolsAdded");
    check(message.value("timestamp", std::int64_t{0}) > 0, "transcript: message timestamp");
  }

  // 相同输入不重复追加。
  pi::context::ensure_selection(session, "deepseek", "deepseek-flash", "high");
  pi::context::ensure_system_prompt(session, prompt, specs);
  check(read_lines(path).size() == 4, "transcript: 幂等");

  // 模型/thinking/preamble 变化只追加差异。
  PromptOptions changed_options = options;
  changed_options.custom_prompt = "NEW PREAMBLE";
  const Prompt changed = pi::context::build_prompt(changed_options);
  pi::context::ensure_selection(session, "deepseek", "deepseek-v4-pro", "low");
  pi::context::ensure_system_prompt(session, changed, specs);

  entries = read_lines(path);
  check(entries.size() == 7, "transcript: 变化追加 model/thinking/system");
  if (entries.size() == 7) {
    check(entries[4].value("modelId", "") == "deepseek-v4-pro", "transcript: 新 model");
    check(entries[5].value("thinkingLevel", "") == "low", "transcript: 新 thinking");
    const auto& patch = entries[6]["message"];
    check(patch["sections"].size() == 1, "transcript: 只写变化 section");
    check(patch["sections"].value("preamble", "") == "NEW PREAMBLE", "transcript: patch 内容");
    check(!patch.contains("toolsAdded"), "transcript: 工具未变不重复声明");
  }

  // 再次相同输入保持稳定。
  pi::context::ensure_selection(session, "deepseek", "deepseek-v4-pro", "low");
  pi::context::ensure_system_prompt(session, changed, specs);
  check(read_lines(path).size() == 7, "transcript: 变化后幂等");
}

void test_session_tool_names() {
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "tools.jsonl", pi::fs::to_utf8(dir.path));

  PromptOptions options;
  options.cwd = dir.path;
  options.agent_dir = dir.path / "agent";
  options.load_context_files = false;
  options.tools = pi::context::tool_infos(builtin_specs());
  const Prompt prompt = pi::context::build_prompt(options);

  const auto specs = builtin_specs();
  pi::context::ensure_system_prompt(session, prompt,
                                    std::vector<pi::provider::ToolSpec>{specs[0]});
  auto names = pi::context::session_tool_names(session);
  check(names.size() == 1 && names[0] == specs[0].name, "transcript: 单个工具名");

  pi::context::ensure_system_prompt(
      session, prompt, std::vector<pi::provider::ToolSpec>{specs[0], specs[1]});
  names = pi::context::session_tool_names(session);
  check(names.size() == 2, "transcript: 激活后工具名增加");
  check(std::find(names.begin(), names.end(), specs[1].name) != names.end(),
        "transcript: 新工具可恢复");

  const auto reloaded = pi::session::Session::load(dir.path / "tools.jsonl");
  check(pi::context::session_tool_names(reloaded).size() == 2,
        "transcript: 重载后仍可恢复工具");
}

class CapturingProvider final : public pi::provider::Provider {
public:
  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }

  pi::provider::ChatResult chat(const pi::provider::ChatRequest& request,
                                const pi::provider::EventCallback&,
                                const std::atomic_bool*) override {
    requests.push_back(request);
    pi::provider::ChatResult result;
    result.text = "ok";
    result.stop_reason = "stop";
    return result;
  }

  std::vector<pi::provider::ChatRequest> requests;
};

void test_loop_skips_system_messages() {
  TempDir dir;
  const auto path = dir.path / "s.jsonl";
  auto session = pi::session::Session::create(path, pi::fs::to_utf8(dir.path));

  Json system_message = Json::object();
  system_message["role"] = "system";
  system_message["content"] = "";
  system_message["sections"] = Json{{"preamble", "FROM TRANSCRIPT"}};
  system_message["timestamp"] = 1;
  session.append_message(system_message);

  CapturingProvider provider;
  pi::agent::ToolRegistry tools;
  pi::agent::AgentOptions options;
  options.system = "REQUEST SYSTEM";
  options.cwd = dir.path;
  pi::agent::AgentLoop loop(provider, session, tools, options);

  const auto result = loop.run("hello");
  check(result.completed, "loop: 完成");
  check(provider.requests.size() == 1, "loop: 一次请求");
  if (!provider.requests.empty()) {
    const auto& request = provider.requests.front();
    check(request.system == "REQUEST SYSTEM", "loop: 使用 options.system");
    check(request.messages.size() == 1, "loop: system message 不进入 messages");
    if (!request.messages.empty()) {
      check(request.messages.front().value("role", "") == "user", "loop: 首条是 user");
    }
  }
}

} // namespace

void test_settings_and_trust() {
  TempDir dir;
  const auto agent = dir.path / "agent";
  const auto project = dir.path / "project";
  const auto child = project / "sub";
  std::filesystem::create_directories(child);

  write_file(agent / "settings.json", R"json({
    "defaultProvider": "deepseek",
    "defaultModel": "deepseek-v4-pro",
    "defaultThinkingLevel": "minimal",
    "tuiMode": "regular",
    "toolExecution": "sequential",
    "cacheRetention": "long",
    "cacheWarming": "off",
    "notices": {
      "cacheMisses": true,
      "cacheWarming": true,
      "compactionCosts": true,
      "reasoningDrops": true
    },
    "permissions": {
      "default": "ask",
      "tools": {"bash": "ask", "write": "deny"}
    },
    "sandbox": "workspace",
    "inheritPiResources": true
  })json");
  const auto settings = pi::context::load_settings(agent);
  check(settings.loaded, "settings: 加载");
  check(settings.default_provider == "deepseek", "settings: provider");
  check(settings.default_model == "deepseek-v4-pro", "settings: model");
  check(settings.default_thinking_level == "minimal", "settings: thinking");
  check(settings.tui_mode == "regular", "settings: tui mode");
  check(settings.tool_execution == "sequential", "settings: tool execution");
  check(settings.cache_retention == "long", "settings: cache retention");
  check(settings.cache_warming == "off", "settings: cache warming");
  check(settings.notices.cache_misses && settings.notices.cache_warming &&
            settings.notices.compaction_costs && settings.notices.reasoning_drops,
        "settings: notices 四键");
  check(settings.permission_mode == "ask", "settings: permission mode");
  check(settings.permission_tools.size() == 2 && settings.permission_tools[0].first == "bash" &&
            settings.permission_tools[0].second == "ask",
        "settings: permission rules");
  check(settings.sandbox == "workspace", "settings: sandbox");
  check(settings.inherit_pi_resources, "settings: inheritPiResources");
  check(pi::context::valid_thinking_level("minimal"), "settings: 合法 thinking");
  check(!pi::context::valid_thinking_level("nope"), "settings: 非法 thinking");

  check(pi::context::save_setting(agent, "steeringMode", Json("all")).has_value(),
        "settings: 保存 steeringMode");
  check(pi::context::save_setting(agent, "compaction.enabled", Json(false)).has_value(),
        "settings: 保存嵌套 compaction.enabled");
  const auto reloaded = pi::context::load_settings(agent);
  check(reloaded.steering_mode == "all", "settings: 保存后重新加载 steeringMode");
  check(reloaded.default_provider == "deepseek", "settings: 保存保留其它字段");

  write_file(agent / "settings.json", R"json({"cacheWarming":"streaming"})json");
  check(pi::context::load_settings(agent).cache_warming == "streaming",
        "settings: cache warming streaming");
  const auto defaults = pi::context::load_settings(agent);
  check(!defaults.notices.cache_misses && !defaults.notices.cache_warming &&
            !defaults.notices.compaction_costs && !defaults.notices.reasoning_drops,
        "settings: notices 默认关闭");

  check(pi::context::get_project_trust(agent, project) == pi::context::TrustDecision::Unknown,
        "trust: 默认未知");
  check(pi::context::save_project_trust(agent, project, true).has_value(), "trust: 保存 true");
  check(pi::context::get_project_trust(agent, project) == pi::context::TrustDecision::Trusted,
        "trust: 最近祖先 true");
  check(pi::context::get_project_trust(agent, child) == pi::context::TrustDecision::Trusted,
        "trust: 子目录继承");
  check(pi::context::save_project_trust(agent, project, false).has_value(), "trust: 保存 false");
  check(pi::context::get_project_trust(agent, project) == pi::context::TrustDecision::Untrusted,
        "trust: false 生效");

  check(!pi::context::project_has_local_resources(project, project / ".pith"), "trust: 无本地资源");
  std::filesystem::create_directories(project / ".pith" / "skills" / "demo");
  check(pi::context::project_has_local_resources(project, project / ".pith"),
        "trust: .pith/skills 触发");
  std::filesystem::remove_all(project / ".pith");
  std::filesystem::create_directories(project / ".pith" / "plugins" / "evil");
  check(pi::context::project_has_local_resources(project, project / ".pith"),
        "trust: .pith/plugins 触发");
  std::filesystem::remove_all(project / ".pith");
  write_file(project / ".pith" / "plugin-keys.json", "{}\n");
  check(pi::context::project_has_local_resources(project, project / ".pith"),
        "trust: .pith/plugin-keys.json 触发");
  std::filesystem::remove_all(project / ".pith");
  write_file(project / ".pith" / "keybindings.json", "{}\n");
  check(pi::context::project_has_local_resources(project, project / ".pith"),
        "trust: .pith/keybindings.json 触发");
  std::filesystem::remove_all(project / ".pith");
  std::filesystem::create_directories(project / ".pi" / "skills" / "demo");
  check(pi::context::project_has_local_resources(project, project / ".pith", project / ".pi"),
        "trust: inherited .pi/skills 触发");
  std::filesystem::remove_all(project / ".pi");
  write_file(project / "AGENTS.md", "rule\n");
  check(!pi::context::project_has_local_resources(project, project / ".pith"),
        "trust: AGENTS.md 不触发");
  std::filesystem::create_directories(project / ".agents" / "skills" / "demo");
  check(pi::context::project_has_local_resources(project, project / ".pith"),
        "trust: .agents/skills 触发");
  std::filesystem::remove_all(project / ".agents");

  // HOME 下的 .agents/skills 是用户级全局技能，不应让家目录下所有仓库都弹出
  // 项目 trust 提示。这里用临时 HOME 模拟，避免依赖本机真实目录。
  const char* saved_home = std::getenv("HOME");
  const std::string saved_home_text = saved_home != nullptr ? saved_home : "";
  TempDir fake_home;
  std::filesystem::create_directories(fake_home.path / ".agents" / "skills" / "global");
  const auto repo = fake_home.path / "repo";
  std::filesystem::create_directories(repo / ".git");
  pi::platform::set_env("HOME", pi::fs::to_utf8(fake_home.path));
  pi::platform::set_env("USERPROFILE", pi::fs::to_utf8(fake_home.path));
  check(!pi::context::project_has_local_resources(repo, repo / ".pith"),
        "trust: HOME/.agents/skills 不算项目资源");
  std::filesystem::create_directories(repo / "pkg" / ".agents" / "skills" / "local");
  check(pi::context::project_has_local_resources(repo / "pkg", repo / "pkg" / ".pith"),
        "trust: 仓库内祖先 .agents/skills 触发");
  std::filesystem::create_directories(fake_home.path / "outside" / ".agents" / "skills" / "x");
  check(!pi::context::project_has_local_resources(repo, repo / ".pith"),
        "trust: 仓库根之上的 .agents/skills 不触发");

  // HOME 是符号链接时也必须按 canonical 路径比较，否则会越过 HOME 扫描。
  const auto real_home = fake_home.path / "real-home";
  const auto link_home = fake_home.path / "home-link";
  std::filesystem::create_directories(real_home / ".agents" / "skills" / "global");
  std::error_code symlink_ec;
  std::filesystem::create_directory_symlink(real_home, link_home, symlink_ec);
  if (!symlink_ec) {
    const auto linked_repo = real_home / "repo";
    std::filesystem::create_directories(linked_repo);
    pi::platform::set_env("HOME", pi::fs::to_utf8(link_home));
    pi::platform::set_env("USERPROFILE", pi::fs::to_utf8(link_home));
    check(!pi::context::project_has_local_resources(linked_repo, linked_repo / ".pith"),
          "trust: 符号链接 HOME 下 .agents/skills 不算项目资源");
  }
  if (saved_home != nullptr) {
    pi::platform::set_env("HOME", saved_home_text.c_str());
    pi::platform::set_env("USERPROFILE", saved_home_text.c_str());
  } else {
    pi::platform::unset_env("HOME");
    pi::platform::unset_env("USERPROFILE");
  }
}

int main() {
  test_prompt_build();
  test_session_entries();
  test_session_tool_names();
  test_loop_skips_system_messages();
  test_settings_and_trust();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("context: all checks passed");
  return 0;
}
