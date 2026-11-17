#include "tui/plugin_ui.hpp"

#include <cctype>

namespace pi::tui {

namespace {

std::string lower_ascii(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const unsigned char c : text) {
    out.push_back(c < 0x80 ? static_cast<char>(std::tolower(c)) : static_cast<char>(c));
  }
  return out;
}

} // namespace

void rebuild_plugin_ui_visible(PluginUiState& state) {
  state.visible.clear();
  const std::string query = lower_ascii(state.query);
  for (const auto& item : state.items) {
    if (query.empty() || lower_ascii(item.label).find(query) != std::string::npos ||
        lower_ascii(item.value).find(query) != std::string::npos) {
      state.visible.push_back(item);
    }
  }
  if (state.selected >= state.visible.size()) {
    state.selected = state.visible.empty() ? 0 : state.visible.size() - 1;
  }
}

PluginUiDecision apply_plugin_ui_key(PluginUiState& state, const Key& key) {
  PluginUiDecision decision;
  if (!state.active) {
    return decision;
  }

  if (state.select) {
    if (state.search && key.kind == Key::Kind::Char) {
      state.query += key.text;
      rebuild_plugin_ui_visible(state);
      state.selected = 0;
      return decision;
    }
    if (state.search && key.kind == Key::Kind::Backspace && !state.query.empty()) {
      state.query.pop_back();
      rebuild_plugin_ui_visible(state);
      state.selected = 0;
      return decision;
    }
    if (state.search && key.kind == Key::Kind::CtrlU) {
      state.query.clear();
      rebuild_plugin_ui_visible(state);
      state.selected = 0;
      return decision;
    }
    if (key.kind == Key::Kind::Up || key.kind == Key::Kind::CtrlP) {
      if (!state.visible.empty()) {
        state.selected = (state.selected + state.visible.size() - 1) % state.visible.size();
      }
    } else if (key.kind == Key::Kind::Down || key.kind == Key::Kind::CtrlN ||
               key.kind == Key::Kind::Tab) {
      if (!state.visible.empty()) {
        state.selected = (state.selected + 1) % state.visible.size();
      }
    } else if (key.kind == Key::Kind::Char && key.text == " " && state.multiple) {
      if (state.selected < state.visible.size()) {
        const std::string& value = state.visible[state.selected].value;
        if (!state.checked.erase(value)) {
          state.checked.insert(value);
        }
      }
    } else if (key.kind == Key::Kind::Enter) {
      decision.multiple = state.multiple;
      if (state.multiple) {
        decision.kind = PluginUiDecision::Kind::Submit;
        for (const auto& item : state.items) {
          if (state.checked.contains(item.value)) {
            decision.values.push_back(item.value);
          }
        }
      } else if (state.selected < state.visible.size()) {
        decision.kind = PluginUiDecision::Kind::Submit;
        decision.value = state.visible[state.selected].value;
      }
    } else if (key.kind == Key::Kind::Escape || key.kind == Key::Kind::CtrlC) {
      decision.kind = PluginUiDecision::Kind::Cancel;
    }
    return decision;
  }

  if (key.kind == Key::Kind::Char) {
    state.input += key.text;
  } else if (key.kind == Key::Kind::Backspace && !state.input.empty()) {
    state.input.pop_back();
  } else if (key.kind == Key::Kind::CtrlU) {
    state.input.clear();
  } else if (key.kind == Key::Kind::Enter) {
    decision.kind = PluginUiDecision::Kind::Submit;
    decision.value = state.input;
  } else if (key.kind == Key::Kind::Escape || key.kind == Key::Kind::CtrlC) {
    decision.kind = PluginUiDecision::Kind::Cancel;
  }
  return decision;
}

} // namespace pi::tui
