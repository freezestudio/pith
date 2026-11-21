#pragma once

// TUI 可配置快捷键：keybindings.json。
//
// 支持 pi 风格的 action → key/keys 映射，但只接受 pith 按键解析器能区分的
// 组合：ctrl+字母与命名键（enter/escape/tab/backspace/delete/方向键/翻页/
// home/end）。alt/shift 组合暂不支持，会给出警告并忽略。

#include "base/error.hpp"
#include "tui/key_parser.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pi::tui {

class Keybindings {
public:
  Keybindings();

  // 默认绑定 + agent 目录 +（可选）项目目录。
  [[nodiscard]] static Keybindings load(const std::filesystem::path& agent_dir,
                                        const std::filesystem::path& project_dir, bool load_project,
                                        bool enabled, std::vector<std::string>& warnings);

  // 只补充 primary 未定义的 action（用于 --inherit-pi-resources）。
  void merge_missing(const Keybindings& fallback);

  // 合并单个 JSON 文件；文件不存在视为无操作，解析失败返回 Error。
  Result<void> merge_file(const std::filesystem::path& path,
                          std::vector<std::string>& warnings);

  [[nodiscard]] bool matches(std::string_view action, const Key& key) const;

  // 规范化后的按键 id（"ctrl+p"、"enter"…）；不可绑定时返回空。
  [[nodiscard]] static std::string key_id(const Key& key);

  // 解析单个绑定字符串；不支持时返回空。
  [[nodiscard]] static std::string parse_binding(std::string_view text);

  // 注册一个 action → 已规范化的按键 id（用于插件快捷键）。
  void bind(std::string action, std::string key_id);

  [[nodiscard]] const std::vector<std::string>& keys_for(std::string_view action) const;

  // 当前生效的绑定（按 action 排序），用于 /hotkeys 与诊断。
  [[nodiscard]] std::vector<std::pair<std::string, std::vector<std::string>>> entries() const;

private:
  void set(std::string action, std::vector<std::string> keys);
  Result<void> apply_json(const std::string& body, std::string_view source,
                          std::vector<std::string>& warnings);

  std::unordered_map<std::string, std::vector<std::string>> bindings_;
};

} // namespace pi::tui
