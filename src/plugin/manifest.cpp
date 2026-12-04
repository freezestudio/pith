#include "plugin/manifest.hpp"
#include "base/fs.hpp"

#include "plugin/signature.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>

namespace pi::plugin {

namespace {

Result<Json> read_json(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return fail("无法读取插件清单: " + pi::fs::to_utf8(path));
  }
  try {
    return Json::parse(in);
  } catch (const std::exception& e) {
    return fail(pi::fs::to_utf8(path) + ": 插件清单 JSON 解析失败: " + e.what());
  }
}

} // namespace

Result<PluginManifest> load_manifest(const std::filesystem::path& path) {
  auto root = read_json(path);
  if (!root) {
    return fail(root.error().message);
  }
  if (!root->is_object()) {
    return fail(pi::fs::to_utf8(path) + ": 插件清单根节点必须是对象");
  }
  PluginManifest manifest;
  manifest.source = path;
  manifest.name = root->value("name", "");
  manifest.version = root->value("version", "0.0.0");
  manifest.api_version = root->value("apiVersion", 1);
  manifest.command = root->value("command", "");
  manifest.library = root->value("library", "");
  manifest.sha256 = root->value("sha256", "");
  manifest.sandbox = root->value("sandbox", "off");
  if (const auto signature = root->find("signature");
      signature != root->end() && signature->is_object()) {
    manifest.signature.algorithm = signature->value("algorithm", "ed25519");
    manifest.signature.key_id = signature->value("keyId", "");
    manifest.signature.value = signature->value("value", "");
  }
  manifest.canonical_payload = canonical_payload(*root);
  if (!root->contains("args") || !(*root)["args"].is_array()) {
    manifest.args.clear();
  } else {
    for (const auto& arg : (*root)["args"]) {
      if (arg.is_string()) {
        manifest.args.push_back(arg.get<std::string>());
      }
    }
  }
  if (const auto read_paths = root->find("readPaths");
      read_paths != root->end() && read_paths->is_array()) {
    for (const auto& item : *read_paths) {
      if (!item.is_string()) {
        continue;
      }
      std::filesystem::path value = pi::fs::from_utf8(item.get<std::string>());
      if (value.is_relative()) {
        value = manifest.source.parent_path() / value;
      }
      manifest.read_paths.push_back(std::move(value));
    }
  }
  if (root->contains("capabilities") && (*root)["capabilities"].is_array()) {
    for (const auto& capability : (*root)["capabilities"]) {
      if (capability.is_string()) {
        manifest.capabilities.push_back(capability.get<std::string>());
      }
    }
  }
  if (root->contains("events") && (*root)["events"].is_array()) {
    for (const auto& event : (*root)["events"]) {
      if (event.is_string()) {
        manifest.events.push_back(event.get<std::string>());
      }
    }
  }
  if (root->contains("commands") && (*root)["commands"].is_array()) {
    for (const auto& command : (*root)["commands"]) {
      if (!command.is_object()) {
        continue;
      }
      PluginCommandSpec spec;
      spec.name = command.value("name", "");
      spec.description = command.value("description", "");
      spec.argument_hint = command.value("argumentHint", "");
      if (!spec.name.empty()) {
        manifest.commands.push_back(std::move(spec));
      }
    }
  }
  if (root->contains("keybindings")) {
    const auto& bindings = (*root)["keybindings"];
    if (bindings.is_object()) {
      for (const auto& [key, value] : bindings.items()) {
        if (value.is_string()) {
          manifest.keybindings.push_back(PluginKeySpec{key, value.get<std::string>()});
        }
      }
    } else if (bindings.is_array()) {
      for (const auto& binding : bindings) {
        if (!binding.is_object()) {
          continue;
        }
        const std::string key = binding.value("key", "");
        const std::string command = binding.value("command", "");
        if (!key.empty() && !command.empty()) {
          manifest.keybindings.push_back(PluginKeySpec{key, command});
        }
      }
    }
  }
  if (root->contains("tools") && (*root)["tools"].is_array()) {
    for (const auto& tool : (*root)["tools"]) {
      if (!tool.is_object()) {
        continue;
      }
      PluginToolSpec spec;
      spec.name = tool.value("name", "");
      spec.description = tool.value("description", "");
      if (tool.contains("parameters") && tool["parameters"].is_object()) {
        spec.parameters = tool["parameters"];
      }
      manifest.tools.push_back(std::move(spec));
    }
  }

  if (manifest.name.empty()) {
    return fail(pi::fs::to_utf8(path) + ": 插件缺少 name");
  }
  if (manifest.api_version != 1) {
    return fail(pi::fs::to_utf8(path) + ": 不支持的插件 apiVersion " +
                std::to_string(manifest.api_version));
  }
  if (manifest.command.empty() && manifest.library.empty() && manifest.tools.empty() &&
      manifest.commands.empty()) {
    return fail(pi::fs::to_utf8(path) + ": 插件必须提供 command、library、tools 或 commands");
  }
  for (const auto& tool : manifest.tools) {
    if (tool.name.empty()) {
      return fail(pi::fs::to_utf8(path) + ": 插件工具缺少 name");
    }
  }
  for (const auto& command : manifest.commands) {
    if (command.name.empty()) {
      return fail(pi::fs::to_utf8(path) + ": 插件命令缺少 name");
    }
  }
  for (const auto& binding : manifest.keybindings) {
    const bool known = std::any_of(
        manifest.commands.begin(), manifest.commands.end(),
        [&](const PluginCommandSpec& command) { return command.name == binding.command; });
    if (!known) {
      return fail(pi::fs::to_utf8(path) + ": 快捷键 " + binding.key + " 指向未知命令 " + binding.command);
    }
  }
  return manifest;
}

bool has_capability(const PluginManifest& manifest, std::string_view capability) {
  return std::find(manifest.capabilities.begin(), manifest.capabilities.end(), capability) !=
         manifest.capabilities.end();
}

bool event_matches(std::string_view pattern, std::string_view event) {
  std::size_t p = 0;
  std::size_t e = 0;
  std::size_t star = std::string_view::npos;
  std::size_t match = 0;
  while (e < event.size()) {
    if (p < pattern.size() && (pattern[p] == event[e])) {
      ++p;
      ++e;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      match = e;
    } else if (star != std::string_view::npos) {
      p = star + 1;
      e = ++match;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') {
    ++p;
  }
  return p == pattern.size();
}

bool wants_event(const PluginManifest& manifest, std::string_view event) {
  if (manifest.events.empty()) {
    return true;
  }
  for (const auto& pattern : manifest.events) {
    if (event_matches(pattern, event)) {
      return true;
    }
  }
  return false;
}

PluginDiscovery discover_plugins(const std::filesystem::path& agent_dir,
                                 const std::filesystem::path& project_dir, bool load_project,
                                 const std::vector<std::filesystem::path>& explicit_paths,
                                 bool enabled) {
  PluginDiscovery out;
  if (!enabled) {
    return out;
  }

  std::vector<std::filesystem::path> roots;
  if (!agent_dir.empty()) {
    roots.push_back(agent_dir / "plugins");
  }
  if (load_project && !project_dir.empty()) {
    roots.push_back(project_dir / "plugins");
  }
  for (const auto& root : roots) {
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) {
      continue;
    }
    std::vector<std::filesystem::path> manifests;
    for (const auto& entry : std::filesystem::directory_iterator(
             root, std::filesystem::directory_options::skip_permission_denied, ec)) {
      const auto manifest = entry.is_directory() ? entry.path() / "pith-plugin.json"
                                                 : entry.path();
      if (manifest.filename() == "pith-plugin.json") {
        manifests.push_back(manifest);
      }
    }
    std::sort(manifests.begin(), manifests.end());
    for (const auto& manifest_path : manifests) {
      auto manifest = load_manifest(manifest_path);
      if (!manifest) {
        out.warnings.push_back(manifest.error().message);
        continue;
      }
      out.plugins.push_back(std::move(*manifest));
    }
  }

  for (const auto& path : explicit_paths) {
    std::error_code ec;
    const auto manifest_path = std::filesystem::is_directory(path, ec)
                                   ? path / "pith-plugin.json"
                                   : path;
    auto manifest = load_manifest(manifest_path);
    if (!manifest) {
      out.warnings.push_back(manifest.error().message);
      continue;
    }
    out.plugins.push_back(std::move(*manifest));
  }

  return out;
}

} // namespace pi::plugin
