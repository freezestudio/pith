#include "context/settings.hpp"
#include "base/fs.hpp"

#include "provider/types.hpp"

#include <fstream>
#include <iterator>
#include <system_error>

namespace pi::context {

namespace {

using Json = provider::Json;

std::filesystem::path normalize_path(const std::filesystem::path& path) {
  std::error_code ec;
  auto canonical = std::filesystem::weakly_canonical(path, ec);
  if (!ec) {
    return canonical;
  }
  ec.clear();
  auto absolute = std::filesystem::absolute(path, ec);
  if (ec) {
    absolute = path;
  }
  return absolute.lexically_normal();
}

bool read_json_file(const std::filesystem::path& path, Json& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  try {
    out = Json::parse(in);
  } catch (const std::exception&) {
    return false;
  }
  return out.is_object();
}

} // namespace

bool valid_thinking_level(std::string_view level) {
  return level == "off" || level == "minimal" || level == "low" || level == "medium" ||
         level == "high" || level == "xhigh" || level == "max";
}

Settings load_settings(const std::filesystem::path& agent_dir) {
  Settings settings;
  if (agent_dir.empty()) {
    return settings;
  }
  Json raw;
  if (!read_json_file(agent_dir / "settings.json", raw)) {
    return settings;
  }
  settings.loaded = true;
  settings.default_provider = raw.value("defaultProvider", "");
  settings.default_model = raw.value("defaultModel", "");
  const std::string level = raw.value("defaultThinkingLevel", "");
  if (valid_thinking_level(level)) {
    settings.default_thinking_level = level;
  }
  settings.tui_mode = raw.value("tuiMode", "");
  settings.inherit_pi_resources = raw.value("inheritPiResources", false);
  settings.hide_thinking_block = raw.value("hideThinkingBlock", false);
  settings.show_images = raw.value("showImages", true);
  if (const auto compaction = raw.find("compaction");
      compaction != raw.end() && compaction->is_object()) {
    if (const auto enabled = compaction->find("enabled");
        enabled != compaction->end() && enabled->is_boolean()) {
      settings.compaction_enabled_set = true;
      settings.compaction_enabled = enabled->get<bool>();
    }
  }
  const std::string sandbox = raw.value("sandbox", "");
  if (sandbox == "off" || sandbox == "workspace") {
    settings.sandbox = sandbox;
  }
  const auto queue_mode = [](const std::string& value) -> std::string {
    if (value == "all") {
      return "all";
    }
    if (value == "one-at-a-time" || value == "one_at_a_time" || value == "oneatatime") {
      return "one-at-a-time";
    }
    return {};
  };
  settings.steering_mode = queue_mode(raw.value("steeringMode", ""));
  settings.follow_up_mode = queue_mode(raw.value("followUpMode", ""));
  const std::string tool_execution = raw.value("toolExecution", "");
  if (tool_execution == "parallel" || tool_execution == "sequential") {
    settings.tool_execution = tool_execution;
  }
  const std::string cache_retention = raw.value("cacheRetention", "");
  if (cache_retention == "none" || cache_retention == "short" || cache_retention == "long") {
    settings.cache_retention = cache_retention;
  }
  const std::string cache_warming = raw.value("cacheWarming", "");
  if (cache_warming == "off" || cache_warming == "idle" || cache_warming == "streaming") {
    settings.cache_warming = cache_warming;
  }
  if (const auto notices = raw.find("notices");
      notices != raw.end() && notices->is_object()) {
    settings.notices.cache_misses = notices->value("cacheMisses", false);
    settings.notices.cache_warming = notices->value("cacheWarming", false);
    settings.notices.compaction_costs = notices->value("compactionCosts", false);
    settings.notices.reasoning_drops = notices->value("reasoningDrops", false);
  }
  if (const auto permissions = raw.find("permissions");
      permissions != raw.end() && permissions->is_object()) {
    const std::string mode = permissions->value("default", "");
    if (mode == "allow" || mode == "ask" || mode == "deny") {
      settings.permission_mode = mode;
    }
    if (const auto tools = permissions->find("tools");
        tools != permissions->end() && tools->is_object()) {
      for (const auto& [pattern, value] : tools->items()) {
        if (!value.is_string()) {
          continue;
        }
        const std::string mode_value = value.get<std::string>();
        if (mode_value == "allow" || mode_value == "ask" || mode_value == "deny") {
          settings.permission_tools.emplace_back(pattern, mode_value);
        }
      }
    }
  }
  settings.theme = raw.value("theme", "");
  if (const auto models = raw.find("models");
      models != raw.end() && models->is_array()) {
    for (const auto& item : *models) {
      if (item.is_string() && !item.get<std::string>().empty()) {
        settings.models.push_back(item.get<std::string>());
      }
    }
  }
  if (const auto extensions = raw.find("extensions");
      extensions != raw.end() && extensions->is_array()) {
    for (const auto& item : *extensions) {
      if (item.is_string() && !item.get<std::string>().empty()) {
        settings.extensions.push_back(item.get<std::string>());
      }
    }
  }
  return settings;
}

Result<void> save_setting(const std::filesystem::path& agent_dir, std::string_view key_path,
                          const provider::Json& value) {
  if (agent_dir.empty()) {
    return fail("agent 目录为空");
  }
  if (key_path.empty()) {
    return fail("settings key 为空");
  }
  std::error_code ec;
  std::filesystem::create_directories(agent_dir, ec);
  const std::filesystem::path path = agent_dir / "settings.json";
  Json root = Json::object();
  if (std::filesystem::exists(path, ec)) {
    if (!read_json_file(path, root)) {
      return fail("settings.json 解析失败，未覆盖原文件");
    }
  }

  std::vector<std::string> parts;
  std::size_t start = 0;
  while (start <= key_path.size()) {
    const std::size_t dot = key_path.find('.', start);
    if (dot == std::string_view::npos) {
      parts.emplace_back(key_path.substr(start));
      break;
    }
    parts.emplace_back(key_path.substr(start, dot - start));
    start = dot + 1;
  }
  if (parts.empty() || parts.back().empty()) {
    return fail("settings key 非法");
  }

  Json* current = &root;
  for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
    if (!(*current)[parts[i]].is_object()) {
      (*current)[parts[i]] = Json::object();
    }
    current = &(*current)[parts[i]];
  }
  (*current)[parts.back()] = value;

  const std::filesystem::path temp = pi::fs::from_utf8(pi::fs::to_utf8(path) + ".tmp");
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      return fail("无法写入 " + pi::fs::to_utf8(temp));
    }
    out << root.dump(2) << '\n';
    if (!out) {
      return fail("写入 settings.json 失败");
    }
  }
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    std::filesystem::remove(temp, ec);
    return fail("替换 settings.json 失败");
  }
  return {};
}

TrustDecision get_project_trust(const std::filesystem::path& agent_dir,
                                const std::filesystem::path& cwd) {
  if (agent_dir.empty()) {
    return TrustDecision::Unknown;
  }
  Json raw;
  if (!read_json_file(agent_dir / "trust.json", raw)) {
    return TrustDecision::Unknown;
  }

  std::filesystem::path dir = normalize_path(cwd);
  while (!dir.empty()) {
    const std::string key = pi::fs::to_utf8(dir);
    const auto it = raw.find(key);
    if (it != raw.end() && it->is_boolean()) {
      return it->get<bool>() ? TrustDecision::Trusted : TrustDecision::Untrusted;
    }
    const auto parent = dir.parent_path();
    if (parent == dir) {
      break;
    }
    dir = parent;
  }
  return TrustDecision::Unknown;
}

Result<void> save_project_trust(const std::filesystem::path& agent_dir,
                                const std::filesystem::path& cwd, bool trusted) {
  if (agent_dir.empty()) {
    return fail("agent 目录为空");
  }
  Json raw = Json::object();
  const auto path = agent_dir / "trust.json";
  Json existing;
  if (read_json_file(path, existing)) {
    raw = std::move(existing);
  }
  raw[pi::fs::to_utf8(normalize_path(cwd))] = trusted;

  std::error_code ec;
  std::filesystem::create_directories(agent_dir, ec);
  if (ec) {
    return fail("无法创建 agent 目录: " + ec.message());
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return fail("无法写入 trust.json");
  }
  out << raw.dump(2) << '\n';
  out.flush();
  if (!out) {
    return fail("写入 trust.json 失败");
  }
  return {};
}

bool project_has_local_resources(const std::filesystem::path& cwd,
                                 const std::filesystem::path& project_dir,
                                 const std::filesystem::path& inherit_project_dir) {
  std::error_code ec;
  for (const auto* dir : {&project_dir, &inherit_project_dir}) {
    if (dir->empty()) {
      continue;
    }
    // 这里必须是“全部可执行/可注入的本地资源”的并集：漏掉任何一项都会让
    // 只带该项的仓库被当成“无本地资源”而自动信任（例如仅含 .pith/plugins
    // 的仓库会在启动时直接执行插件命令）。
    for (const auto* name : {"models.json", "mcp.json", "settings.json", "extensions", "skills",
                             "prompts", "themes", "plugins", "plugin-keys.json",
                             "keybindings.json", "SYSTEM.md"}) {
      if (std::filesystem::exists(*dir / name, ec)) {
        return true;
      }
    }
  }

  // AGENTS.md/CLAUDE.md 是项目指令，不受 project trust 门控（与 pi 一致）。
  // 需要信任的是项目里的可执行资源，例如 .agents/skills。
  //
  // 与 pi 一致：从 cwd 向上查找，到仓库根为止；HOME 下的 .agents/skills 是
  // 用户级全局技能，不属于项目资源，否则家目录下的任何仓库都会被误判为
  // “存在本地资源”而弹出 trust 提示。
  const auto cwd_norm = normalize_path(cwd);
  std::filesystem::path home;
  if (const char* env = std::getenv("HOME"); env != nullptr && *env != '\0') {
    home = normalize_path(env);
  }
  std::filesystem::path dir = cwd_norm;
  while (!dir.empty()) {
    if (dir != home && std::filesystem::is_directory(dir / ".agents" / "skills", ec)) {
      return true;
    }
    if (std::filesystem::exists(dir / ".git", ec)) {
      break; // 仓库根：其上方的 .agents/skills 不属于本项目。
    }
    if (dir == home) {
      break;
    }
    const auto parent = dir.parent_path();
    if (parent == dir) {
      break;
    }
    dir = parent;
  }
  return false;
}

} // namespace pi::context
