#pragma once

// 插件清单：pith-plugin.json 的解析与发现。
//
// 进程外插件通过 command/args 启动；进程内插件为动态库（plugin_v1.h）。

#include "base/error.hpp"
#include "base/json.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace pi::plugin {

// 清单中的 Ed25519 签名；value 为 base64(64 字节)。
struct PluginSignature {
  std::string algorithm = "ed25519";
  std::string key_id;
  std::string value;
};

struct PluginCommandSpec {
  std::string name;
  std::string description;
  std::string argument_hint;
};

struct PluginKeySpec {
  std::string key;
  std::string command;
};

struct PluginToolSpec {
  std::string name;
  std::string description;
  Json parameters = Json::object();
};

struct PluginManifest {
  std::string name;
  std::string version;
  int api_version = 1;
  std::string command;
  // 进程内插件动态库；与 command 二选一。
  std::filesystem::path library;
  // library 的 SHA-256（十六进制）；为空表示不校验。
  std::string sha256;
  // 清单签名；未签名为空 value。
  PluginSignature signature;
  // 待验签载荷：清单去掉 signature 后的规范化 JSON。
  std::string canonical_payload;
  // 进程外插件沙箱：off（默认）/ workspace（限制写路径）。
  std::string sandbox = "off";
  // workspace 沙箱根；由 Manager::start 注入，不写入清单。
  std::filesystem::path sandbox_root;
  std::vector<std::string> args;
  // AppContainer 沙箱额外只读/可执行路径（相对清单目录解析）。
  std::vector<std::filesystem::path> read_paths;
  std::vector<std::string> capabilities;
  // 事件订阅（支持 * 通配）；空表示全部事件。
  std::vector<std::string> events;
  std::vector<PluginToolSpec> tools;
  // 插件命令（/name）与可选快捷键。
  std::vector<PluginCommandSpec> commands;
  std::vector<PluginKeySpec> keybindings;
  std::filesystem::path source;
};

struct PluginDiscovery {
  std::vector<PluginManifest> plugins;
  std::vector<std::string> warnings;
};

// 解析单个 pith-plugin.json。
[[nodiscard]] Result<PluginManifest> load_manifest(const std::filesystem::path& path);

// capability 是否声明（tool/event/ui/fs/network）。
[[nodiscard]] bool has_capability(const PluginManifest& manifest, std::string_view capability);

// 事件名 glob 匹配（仅 * 通配）。
[[nodiscard]] bool event_matches(std::string_view pattern, std::string_view event);

// 插件是否订阅该事件；events 为空表示全部。
[[nodiscard]] bool wants_event(const PluginManifest& manifest, std::string_view event);

// 扫描 <agent>/plugins/*、<project>/plugins/* 与显式路径。
[[nodiscard]] PluginDiscovery discover_plugins(const std::filesystem::path& agent_dir,
                                               const std::filesystem::path& project_dir,
                                               bool load_project,
                                               const std::vector<std::filesystem::path>& explicit_paths,
                                               bool enabled);

} // namespace pi::plugin
