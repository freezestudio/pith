#include "tui/keybindings.hpp"
#include "base/fs.hpp"

#include "provider/types.hpp"
#include "base/utf8.hpp"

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
      "app.clipboard.pasteImage",
      "app.search",
      "app.editor.external",
      "app.exit",
      "app.interrupt",
      "app.message.copy",
      "app.message.dequeue",
      "app.message.followUp",
      "app.model.cycleBackward",
      "app.model.cycleForward",
      "app.model.select",
      "app.suspend",
      "app.thinking.cycle",
      "app.thinking.toggle",
      "app.tools.expand",
      "tui.editor.cursorDown",
      "tui.editor.cursorLeft",
      "tui.editor.cursorLineEnd",
      "tui.editor.cursorLineStart",
      "tui.editor.cursorRight",
      "tui.editor.cursorUp",
      "tui.editor.cursorWordLeft",
      "tui.editor.cursorWordRight",
      "tui.editor.deleteCharBackward",
      "tui.editor.deleteCharForward",
      "tui.editor.deleteToLineEnd",
      "tui.editor.deleteToLineStart",
      "tui.editor.deleteWordBackward",
      "tui.editor.deleteWordForward",
      "tui.editor.historyNext",
      "tui.editor.historyPrevious",
      "tui.editor.pageDown",
      "tui.editor.pageUp",
      "tui.editor.undo",
      "tui.editor.yank",
      "tui.editor.yankPop",
      "tui.input.submit",
      "tui.input.tab",
      "tui.input.newLine",
      "tui.select.cancel",
      "tui.select.confirm",
      "tui.select.down",
      "tui.select.up",
      "tui.altScreen.bottom",
      "tui.altScreen.lineDown",
      "tui.altScreen.lineUp",
      "tui.altScreen.nextPrompt",
      "tui.altScreen.previousPrompt",
      "tui.altScreen.top",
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

std::string modifier_prefix(unsigned modifiers) {
  std::string out;
  if ((modifiers & kModCtrl) != 0) {
    out += "ctrl+";
  }
  if ((modifiers & kModAlt) != 0) {
    out += "alt+";
  }
  if ((modifiers & kModShift) != 0) {
    out += "shift+";
  }
  if ((modifiers & kModMeta) != 0) {
    out += "meta+";
  }
  return out;
}

bool is_single_codepoint(std::string_view text) {
  return !text.empty() && pi::utf8::next_codepoint(text, 0) == text.size();
}

std::string named_key(std::string_view name) {
  if (name == "enter" || name == "return") {
    return "enter";
  }
  if (name == "escape" || name == "esc") {
    return "escape";
  }
  if (name == "tab") {
    return "tab";
  }
  if (name == "backspace") {
    return "backspace";
  }
  if (name == "delete" || name == "del") {
    return "delete";
  }
  if (name == "up" || name == "down" || name == "left" || name == "right") {
    return std::string{name};
  }
  if (name == "home" || name == "end") {
    return std::string{name};
  }
  if (name == "pageup" || name == "pgup") {
    return "pageup";
  }
  if (name == "pagedown" || name == "pgdn" || name == "pgdown") {
    return "pagedown";
  }
  return {};
}

} // namespace

Keybindings::Keybindings() {
  set("app.clear", {"ctrl+c"});
  set("app.clipboard.pasteImage", {"ctrl+v"});
  set("app.search", {"ctrl+f", "ctrl+shift+f"});
  set("app.editor.external", {"ctrl+g"});
  set("app.exit", {"ctrl+d"});
  set("app.interrupt", {"escape"});
  set("app.message.copy", {"ctrl+x"});
  set("app.message.followUp", {"alt+enter"});
  set("app.message.dequeue", {"alt+up"});
  set("app.model.cycleBackward", {"ctrl+shift+p"});
  set("app.model.cycleForward", {"ctrl+p"});
  set("app.model.select", {"ctrl+l"});
  set("app.suspend", {"ctrl+z"});
  set("app.thinking.cycle", {"shift+tab"});
  set("app.thinking.toggle", {"ctrl+t"});
  set("app.tools.expand", {"ctrl+o"});

  set("tui.editor.cursorUp", {"up"});
  set("tui.editor.cursorDown", {"down"});
  set("tui.editor.cursorLeft", {"left", "ctrl+b"});
  set("tui.editor.cursorRight", {"right", "ctrl+f"});
  set("tui.editor.cursorLineStart", {"home", "ctrl+a"});
  set("tui.editor.cursorLineEnd", {"end", "ctrl+e"});
  set("tui.editor.cursorWordLeft", {"alt+left", "ctrl+left", "alt+b"});
  set("tui.editor.cursorWordRight", {"alt+right", "ctrl+right", "alt+f"});
  set("tui.editor.deleteCharBackward", {"backspace"});
  set("tui.editor.deleteCharForward", {"delete"});
  set("tui.editor.deleteWordBackward", {"ctrl+w", "alt+backspace"});
  set("tui.editor.deleteWordForward", {"alt+d"});
  set("tui.editor.deleteToLineStart", {"ctrl+u"});
  set("tui.editor.deleteToLineEnd", {"ctrl+k"});
  set("tui.editor.undo", {"ctrl+-", "ctrl+_"});
  set("tui.editor.yank", {"ctrl+y"});
  set("tui.editor.yankPop", {"alt+y"});
  set("tui.editor.historyPrevious", {"up"});
  set("tui.editor.historyNext", {"down", "ctrl+n"});
  set("tui.editor.pageUp", {"pageup"});
  set("tui.editor.pageDown", {"pagedown"});

  set("tui.input.submit", {"enter"});
  set("tui.input.tab", {"tab"});
  set("tui.input.newLine", {"shift+enter", "ctrl+j"});
  set("tui.select.up", {"up"});
  set("tui.select.down", {"down"});
  set("tui.select.confirm", {"enter"});
  set("tui.select.cancel", {"escape", "ctrl+c"});

  set("tui.altScreen.top", {"ctrl+home"});
  set("tui.altScreen.bottom", {"ctrl+end"});
  set("tui.altScreen.lineUp", {"alt+pageup"});
  set("tui.altScreen.lineDown", {"alt+pagedown"});
  set("tui.altScreen.previousPrompt", {"ctrl+shift+up"});
  set("tui.altScreen.nextPrompt", {"ctrl+shift+down"});
}

std::string Keybindings::key_id(const Key& key) {
  if (key.kind == Key::Kind::AltEnter) {
    return "alt+enter";
  }
  if (key.kind == Key::Kind::Char) {
    if (key.modifiers == 0 || !is_single_codepoint(key.text)) {
      return {};
    }
    return modifier_prefix(key.modifiers) + key.text;
  }
  if (key.kind == Key::Kind::Paste || key.kind == Key::Kind::Mouse ||
      key.kind == Key::Kind::Unknown) {
    return {};
  }

  unsigned modifiers = key.modifiers;
  std::string base;
  switch (key.kind) {
  case Key::Kind::Enter:
    base = "enter";
    break;
  case Key::Kind::Backspace:
    base = "backspace";
    break;
  case Key::Kind::Delete:
    base = "delete";
    break;
  case Key::Kind::Left:
    base = "left";
    break;
  case Key::Kind::Right:
    base = "right";
    break;
  case Key::Kind::Up:
    base = "up";
    break;
  case Key::Kind::Down:
    base = "down";
    break;
  case Key::Kind::Home:
    base = "home";
    break;
  case Key::Kind::End:
    base = "end";
    break;
  case Key::Kind::CtrlA:
    base = "a";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::CtrlB:
    base = "b";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::CtrlC:
    base = "c";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::CtrlD:
    base = "d";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::CtrlE:
    base = "e";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::CtrlF:
    base = "f";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::CtrlK:
    base = "k";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::CtrlN:
    base = "n";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::CtrlP:
    base = "p";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::CtrlU:
    base = "u";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::CtrlW:
    base = "w";
    modifiers |= kModCtrl;
    break;
  case Key::Kind::PageUp:
    base = "pageup";
    break;
  case Key::Kind::PageDown:
    base = "pagedown";
    break;
  case Key::Kind::Escape:
    base = "escape";
    break;
  case Key::Kind::Tab:
    base = "tab";
    break;
  case Key::Kind::CtrlOther:
    if (key.ctrl >= 'a' && key.ctrl <= 'z') {
      base = std::string(1, key.ctrl);
      modifiers |= kModCtrl;
    }
    break;
  case Key::Kind::AltEnter:
  case Key::Kind::Char:
  case Key::Kind::Paste:
  case Key::Kind::Mouse:
  case Key::Kind::Unknown:
    break;
  }
  if (base.empty()) {
    return {};
  }
  return modifier_prefix(modifiers) + base;
}

std::string Keybindings::parse_binding(std::string_view text) {
  const std::string value = lower_trim(text);
  if (value.empty()) {
    return {};
  }
  if (value.find('+') == std::string::npos) {
    // 无修饰的普通字符仍不可绑定，避免与输入冲突。
    return named_key(value);
  }

  std::vector<std::string> parts;
  std::size_t start = 0;
  while (true) {
    const std::size_t plus = value.find('+', start);
    if (plus == std::string::npos) {
      parts.push_back(value.substr(start));
      break;
    }
    parts.push_back(value.substr(start, plus - start));
    start = plus + 1;
  }
  if (parts.size() < 2) {
    return {};
  }

  std::string key = parts.back();
  unsigned modifiers = 0;
  for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
    const std::string& part = parts[i];
    if (part == "ctrl" || part == "control") {
      modifiers |= kModCtrl;
    } else if (part == "alt" || part == "option" || part == "opt") {
      modifiers |= kModAlt;
    } else if (part == "shift") {
      modifiers |= kModShift;
    } else if (part == "meta" || part == "super" || part == "cmd" || part == "command") {
      modifiers |= kModMeta;
    } else {
      return {};
    }
  }
  if (modifiers == 0) {
    return {};
  }

  std::string base;
  if (key.size() == 1) {
    base = std::move(key);
  } else {
    base = named_key(key);
  }
  if (base.empty()) {
    return {};
  }
  return modifier_prefix(modifiers) + base;
}

Result<void> Keybindings::merge_file(const std::filesystem::path& path,
                                     std::vector<std::string>& warnings) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return {};
  }
  std::string body{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
      static_cast<unsigned char>(body[1]) == 0xBB && static_cast<unsigned char>(body[2]) == 0xBF) {
    body.erase(0, 3);
  }
  return apply_json(body, pi::fs::to_utf8(path), warnings);
}

Result<void> Keybindings::apply_json(const std::string& body, std::string_view source,
                                     std::vector<std::string>& warnings) {
  Json root;
  try {
    root = Json::parse(body);
  } catch (const std::exception& e) {
    return fail(std::string{source} + ": keybindings JSON 解析失败: " + e.what());
  }
  if (!root.is_object()) {
    return fail(std::string{source} + ": keybindings 根节点必须是对象");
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
  return {};
}

Keybindings Keybindings::load(const std::filesystem::path& agent_dir,
                              const std::filesystem::path& project_dir, bool load_project,
                              bool enabled, std::vector<std::string>& warnings) {
  Keybindings bindings;
  if (!enabled) {
    return bindings;
  }
  if (!agent_dir.empty()) {
    if (auto merged = bindings.merge_file(agent_dir / "keybindings.json", warnings); !merged) {
      warnings.push_back(merged.error().message);
    }
  }
  if (load_project && !project_dir.empty()) {
    if (auto merged = bindings.merge_file(project_dir / "keybindings.json", warnings); !merged) {
      warnings.push_back(merged.error().message);
    }
  }
  return bindings;
}

std::vector<std::pair<std::string, std::vector<std::string>>> Keybindings::entries() const {
  std::vector<std::pair<std::string, std::vector<std::string>>> out;
  out.reserve(bindings_.size());
  for (const auto& [action, keys] : bindings_) {
    out.emplace_back(action, keys);
  }
  std::sort(out.begin(), out.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  return out;
}

void Keybindings::merge_missing(const Keybindings& fallback) {
  for (const auto& [action, keys] : fallback.bindings_) {
    if (!bindings_.contains(action)) {
      bindings_[action] = keys;
    }
  }
}

void Keybindings::bind(std::string action, std::string key_id) {
  if (!action.empty() && !key_id.empty()) {
    bindings_[std::move(action)] = {std::move(key_id)};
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
