#pragma once

// 插件 UI 状态与按键处理（纯逻辑，供 TUI 与单测复用）。

#include "tui/key_parser.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace pi::tui {

struct PluginUiItem {
  std::string value;
  std::string label;
};

struct PluginUiState {
  bool active = false;
  bool select = false;
  std::string title;
  std::vector<PluginUiItem> items;
  std::size_t selected = 0;
  std::string input;
};

struct PluginUiDecision {
  enum class Kind { None, Submit, Cancel };
  Kind kind = Kind::None;
  std::string value;
};

// 根据按键更新 state；返回 Submit/Cancel 表示请求已决定。
PluginUiDecision apply_plugin_ui_key(PluginUiState& state, const Key& key);

} // namespace pi::tui
