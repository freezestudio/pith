#include "tui/keybindings.hpp"

#include "provider/types.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <unordered_set>

namespace pi::tui {

namespace {

using Json = provider::Json;

const std::unordered_set<std::string>& known_actions() {
  static const std::unordered_set<std::string> actions = {
      "app.clear",
      "app.search",
      "app.editor.external",
      "app.exit",
      "app.interrupt",
      "app.message.copy",
      "app.model.cycleForward",
      "app.tools.expand",
      "tui.editor.cursorDown",
      "tui.editor.cursorLeft",
      "tui.editor.cursorLineEnd",
      "tui.editor.cursorLineStart",
      "tui.editor.cursorRight",
      "tui.editor.cursorUp",
      "tui.editor.deleteCharBackward",
      "tui.editor.deleteCharForward",
      "tui.editor.deleteToLineEnd",
      "tui.editor.deleteToLineStart",
      "tui.editor.deleteWordBackward",
      "tui.editor.historyNext",
      "tui.editor.historyPrevious",
      "tui.editor.pageDown",
      "tui.editor.pageUp",
      "tui.input.submit",
      "tui.input.tab",
      "tui.select.cancel",
      "tui.select.confirm",
      "tui.select.down",
      "tui.select.up",
  };
  return actions;
}

std::string lower_trim(std::string_view text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
    ++begin;
  }
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
    --end;
  }
  std::string out;
  out.reserve(end - begin);
  for (std::size_t i = begin; i < end; ++i) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(text[i]))));
  }
  return out;
}

} // namespace

Keybindings::Keybindings() {
  set("app.clear", {"ctrl+c"});
  set("app.search", {"ctrl+f"});
  set("app.editor.external", {"ctrl+g"});
  set("app.exit", {"ctrl+d"});
  set("app.interrupt", {"escape"});
  set("app.message.copy", {"ctrl+x"});
  set("app.model.cycleForward", {"ctrl+p"});
  set("app.tools.expand", {"ctrl+o"});

  set("tui.editor.cursorUp", {"up"});
  set("tui.editor.cursorDown", {"down"});
  set("tui.editor.cursorLeft", {"left", "ctrl+b"});
  set("tui.editor.cursorRight", {"right", "ctrl+f"});
  set("tui.editor.cursorLineStart", {"home", "ctrl+a"});
  set("tui.editor.cursorLineEnd", {"end", "ctrl+e"});
  set("tui.editor.deleteCharBackward", {"backspace"});
  set("tui.editor.deleteCharForward", {"delete"});
  set("tui.editor.deleteWordBackward", {"ctrl+w"});
  set("tui.editor.deleteToLineStart", {"ctrl+u"});
  set("tui.editor.deleteToLineEnd", {"ctrl+k"});
  set("tui.editor.historyPrevious", {"up"});
  set("tui.editor.historyNext", {"down", "ctrl+n"});
  set("tui.editor.pageUp", {"pageup"});
  set("tui.editor.pageDown", {"pagedown"});

  set("tui.input.submit", {"enter"});
  set("tui.input.tab", {"tab"});
  set("tui.select.up", {"up"});
  set("tui.select.down", {"down"});
  set("tui.select.confirm", {"enter"});
  set("tui.select.cancel", {"escape", "ctrl+c"});
}

std::string Keybindings::key_id(const Key& key) {
  switch (key.kind) {
  case Key::Kind::Enter:
    return "enter";
  case Key::Kind::Backspace:
    return "backspace";
  case Key::Kind::Delete:
    return "delete";
  case Key::Kind::Left:
    return "left";
  case Key::Kind::Right:
    return "right";
  case Key::Kind::Up:
    return "up";
  case Key::Kind::Down:
    return "down";
  case Key::Kind::Home:
    return "home";
  case Key::Kind::End:
    return "end";
  case Key::Kind::CtrlA:
    return "ctrl+a";
  case Key::Kind::CtrlB:
    return "ctrl+b";
  case Key::Kind::CtrlC:
    return "ctrl+c";
  case Key::Kind::CtrlD:
    return "ctrl+d";
  case Key::Kind::CtrlE:
    return "ctrl+e";
  case Key::Kind::CtrlF:
    return "ctrl+f";
  case Key::Kind::CtrlK:
    return "ctrl+k";
  case Key::Kind::CtrlN:
    return "ctrl+n";
  case Key::Kind::CtrlP:
    return "ctrl+p";
  case Key::Kind::CtrlU:
    return "ctrl+u";
  case Key::Kind::CtrlW:
    return "ctrl+w";
  case Key::Kind::PageUp:
    return "pageup";
  case Key::Kind::PageDown:
    return "pagedown";
  case Key::Kind::Escape:
    return "escape";
  case Key::Kind::Tab:
    return "tab";
  case Key::Kind::CtrlOther:
    if (key.ctrl >= 'a' && key.ctrl <= 'z') {
      return std::string{"ctrl+"} + key.ctrl;
    }
    return {};
  case Key::Kind::Char:
  case Key::Kind::Mouse:
  case Key::Kind::Unknown:
    return {};
  }
  return {};
}

std::string Keybindings::parse_binding(std::string_view text) {
  const std::string value = lower_trim(text);
  if (value.empty()) {
    return {};
  }
  if (value.find('+') == std::string::npos) {
    if (value == "enter" || value == "return") {
      return "enter";
    }
    if (value == "escape" || value == "esc") {
      return "escape";
    }
    if (value == "tab") {
      return "tab";
    }
    if (value == "backspace") {
      return "backspace";
    }
    if (value == "delete" || value == "del") {
      return "delete";
    }
    if (value == "up" || value == "down" || value == "left" || value == "right") {
      return value;
    }
    if (value == "home" || value == "end") {
      return value;
    }
    if (value == "pageup" || value == "pgup") {
      return "pageup";
    }
    if (value == "pagedown" || value == "pgdn" || value == "pgdown") {
      return "pagedown";
    }
    return {};
  }

  const std::size_t plus = value.find('+');
  if (plus == std::string::npos) {
    return {};
  }
  const std::string modifier = value.substr(0, plus);
  const std::string key = value.substr(plus + 1);
  if ((modifier != "ctrl" && modifier != "control") || key.size() != 1 || key[0] < 'a' ||
      key[0] > 'z') {
    return {};
  }
  return "ctrl+" + key;
}

bool Keybindings::merge_file(const std::filesystem::path& path,
                             std::vector<std::string>& warnings) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  std::string body{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
      static_cast<unsigned char>(body[1]) == 0xBB && static_cast<unsigned char>(body[2]) == 0xBF) {
    body.erase(0, 3);
  }
  apply_json(body, path.generic_string(), warnings);
  return true;
}

void Keybindings::apply_json(const std::string& body, std::string_view source,
                             std::vector<std::string>& warnings) {
  Json root;
  try {
    root = Json::parse(body);
  } catch (const std::exception& e) {
    warnings.push_back(std::string{source} + ": keybindings JSON 解析失败: " + e.what());
    return;
  }
  if (!root.is_object()) {
    warnings.push_back(std::string{source} + ": keybindings 根节点必须是对象");
    return;
  }

  for (auto it = root.begin(); it != root.end(); ++it) {
    const std::string action = it.key();
    if (!known_actions().contains(action)) {
      warnings.push_back(std::string{source} + ": 未知 action: " + action);
      continue;
    }

    std::vector<std::string> keys;
    const auto append = [&](const Json& item) {
      if (!item.is_string()) {
        warnings.push_back(std::string{source} + ": " + action + " 的值必须是字符串");
        return;
      }
      const std::string parsed = parse_binding(item.get<std::string>());
      if (parsed.empty()) {
        warnings.push_back(std::string{source} + ": 不支持按键 \"" + item.get<std::string>() +
                           "\"（" + action + "）");
        return;
      }
      keys.push_back(parsed);
    };

    if (it->is_string()) {
      append(*it);
    } else if (it->is_array()) {
      for (const auto& item : *it) {
        append(item);
      }
    } else {
      warnings.push_back(std::string{source} + ": " + action + " 必须是字符串或数组");
      continue;
    }

    if (!keys.empty()) {
      set(action, std::move(keys));
    }
  }
}

Keybindings Keybindings::load(const std::filesystem::path& agent_dir,
                              const std::filesystem::path& project_dir, bool load_project,
                              bool enabled, std::vector<std::string>& warnings) {
  Keybindings bindings;
  if (!enabled) {
    return bindings;
  }
  if (!agent_dir.empty()) {
    bindings.merge_file(agent_dir / "keybindings.json", warnings);
  }
  if (load_project && !project_dir.empty()) {
    bindings.merge_file(project_dir / "keybindings.json", warnings);
  }
  return bindings;
}

void Keybindings::merge_missing(const Keybindings& fallback) {
  for (const auto& [action, keys] : fallback.bindings_) {
    if (!bindings_.contains(action)) {
      bindings_[action] = keys;
    }
  }
}

bool Keybindings::matches(std::string_view action, const Key& key) const {
  const std::string id = key_id(key);
  if (id.empty()) {
    return false;
  }
  const auto it = bindings_.find(std::string{action});
  if (it == bindings_.end()) {
    return false;
  }
  return std::find(it->second.begin(), it->second.end(), id) != it->second.end();
}

const std::vector<std::string>& Keybindings::keys_for(std::string_view action) const {
  static const std::vector<std::string> kEmpty;
  const auto it = bindings_.find(std::string{action});
  return it == bindings_.end() ? kEmpty : it->second;
}

void Keybindings::set(std::string action, std::vector<std::string> keys) {
  bindings_[std::move(action)] = std::move(keys);
}

} // namespace pi::tui
