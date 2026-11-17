#include "context/settings.hpp"

#include "provider/types.hpp"

#include <fstream>
#include <iterator>
#include <system_error>

namespace pi::context {

namespace {

using Json = provider::Json;

std::filesystem::path normalize_path(const std::filesystem::path& path) {
  std::error_code ec;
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

const std::vector<std::string_view> kTrustedNames = {
    "AGENTS.override.md", "AGENTS.md", "AGENTS.MD", "CLAUDE.md", "CLAUDE.MD", "SYSTEM.md"};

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
  if (cache_warming == "off" || cache_warming == "idle") {
    settings.cache_warming = cache_warming;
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

bool save_setting(const std::filesystem::path& agent_dir, std::string_view key_path,
                  const provider::Json& value, std::string& error) {
  if (agent_dir.empty()) {
    error = "agent 目录为空";
    return false;
  }
  if (key_path.empty()) {
    error = "settings key 为空";
    return false;
  }
  std::error_code ec;
  std::filesystem::create_directories(agent_dir, ec);
  const std::filesystem::path path = agent_dir / "settings.json";
  Json root = Json::object();
  if (std::filesystem::exists(path, ec)) {
    if (!read_json_file(path, root)) {
      error = "settings.json 解析失败，未覆盖原文件";
      return false;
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
    error = "settings key 非法";
    return false;
  }

  Json* current = &root;
  for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
    if (!(*current)[parts[i]].is_object()) {
      (*current)[parts[i]] = Json::object();
    }
    current = &(*current)[parts[i]];
  }
  (*current)[parts.back()] = value;

  const std::filesystem::path temp = path.string() + ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      error = "无法写入 " + temp.string();
      return false;
    }
    out << root.dump(2) << '\n';
    if (!out) {
      error = "写入 settings.json 失败";
      return false;
    }
  }
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    std::filesystem::remove(temp, ec);
    error = "替换 settings.json 失败";
    return false;
  }
  return true;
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
    const std::string key = dir.generic_string();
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

bool save_project_trust(const std::filesystem::path& agent_dir, const std::filesystem::path& cwd,
                        bool trusted, std::string& error) {
  if (agent_dir.empty()) {
    error = "agent 目录为空";
    return false;
  }
  Json raw = Json::object();
  const auto path = agent_dir / "trust.json";
  Json existing;
  if (read_json_file(path, existing)) {
    raw = std::move(existing);
  }
  raw[normalize_path(cwd).generic_string()] = trusted;

  std::error_code ec;
  std::filesystem::create_directories(agent_dir, ec);
  if (ec) {
    error = "无法创建 agent 目录: " + ec.message();
    return false;
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "无法写入 trust.json";
    return false;
  }
  out << raw.dump(2) << '\n';
  out.flush();
  if (!out) {
    error = "写入 trust.json 失败";
    return false;
  }
  return true;
}

bool project_has_local_resources(const std::filesystem::path& cwd,
                                 const std::filesystem::path& project_dir,
                                 const std::filesystem::path& inherit_project_dir) {
  std::error_code ec;
  for (const auto* dir : {&project_dir, &inherit_project_dir}) {
    if (dir->empty()) {
      continue;
    }
    for (const auto* name : {"models.json", "mcp.json", "settings.json", "extensions", "skills",
                             "prompts", "themes", "SYSTEM.md"}) {
      if (std::filesystem::exists(*dir / name, ec)) {
        return true;
      }
    }
  }

  const auto cwd_norm = normalize_path(cwd);
  std::filesystem::path dir = cwd_norm;
  while (!dir.empty()) {
    for (const auto name : kTrustedNames) {
      if (std::filesystem::is_regular_file(dir / std::string{name}, ec)) {
        return true;
      }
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
