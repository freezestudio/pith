#include "tui/plugin_ui.hpp"

namespace pi::tui {

PluginUiDecision apply_plugin_ui_key(PluginUiState& state, const Key& key) {
  PluginUiDecision decision;
  if (!state.active) {
    return decision;
  }

  if (state.select) {
    if (key.kind == Key::Kind::Up || key.kind == Key::Kind::CtrlP) {
      if (!state.items.empty()) {
        state.selected = (state.selected + state.items.size() - 1) % state.items.size();
      }
    } else if (key.kind == Key::Kind::Down || key.kind == Key::Kind::CtrlN ||
               key.kind == Key::Kind::Tab) {
      if (!state.items.empty()) {
        state.selected = (state.selected + 1) % state.items.size();
      }
    } else if (key.kind == Key::Kind::Enter) {
      if (state.selected < state.items.size()) {
        decision.kind = PluginUiDecision::Kind::Submit;
        decision.value = state.items[state.selected].value;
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
