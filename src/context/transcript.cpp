#include "context/transcript.hpp"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

namespace pi::context {

namespace {

using Json = provider::Json;

struct SelectionState {
  std::string provider;
  std::string model;
  std::string thinking;
  bool has_model = false;
  bool has_thinking = false;
};

SelectionState read_selection(const session::Session& session) {
  SelectionState state;
  for (const auto& entry : session.entries()) {
    if (entry.is("model_change")) {
      const auto& raw = entry.raw();
      state.provider = raw.value("provider", "");
      state.model = raw.value("modelId", "");
      state.has_model = true;
    } else if (entry.is("thinking_level_change")) {
      state.thinking = entry.raw().value("thinkingLevel", "");
      state.has_thinking = true;
    }
  }
  return state;
}

struct SystemState {
  bool found = false;
  Json sections = Json::object();
  std::unordered_map<std::string, Json> tools;
};

Json tool_spec_json(const provider::ToolSpec& spec) {
  Json out = Json::object();
  out["name"] = spec.name;
  out["description"] = spec.description;
  out["parameters"] = spec.parameters;
  return out;
}

SystemState read_system_state(const session::Session& session) {
  SystemState state;
  for (const auto& entry : session.entries()) {
    if (!entry.is_message()) {
      continue;
    }
    const auto& message = entry.message().raw();
    if (message.value("role", "") != "system") {
      continue;
    }
    state.found = true;

    const auto sections = message.find("sections");
    if (sections != message.end() && sections->is_object()) {
      for (auto it = sections->begin(); it != sections->end(); ++it) {
        if (it->is_null()) {
          state.sections.erase(it.key());
        } else {
          state.sections[it.key()] = *it;
        }
      }
    }

    const auto added = message.find("toolsAdded");
    if (added != message.end() && added->is_array()) {
      for (const auto& tool : *added) {
        const std::string name = tool.value("name", "");
        if (!name.empty()) {
          state.tools[name] = tool;
        }
      }
    }
    const auto removed = message.find("toolsRemoved");
    if (removed != message.end() && removed->is_array()) {
      for (const auto& name : *removed) {
        if (name.is_string()) {
          state.tools.erase(name.get<std::string>());
        }
      }
    }
  }
  return state;
}

void append_system_message(session::Session& session, Json sections, Json tools_added,
                           Json tools_removed) {
  Json message = Json::object();
  message["role"] = "system";
  message["content"] = "";
  if (!sections.empty()) {
    message["sections"] = std::move(sections);
  }
  message["timestamp"] = session::epoch_millis_now();
  if (!tools_added.empty()) {
    message["toolsAdded"] = std::move(tools_added);
  }
  if (!tools_removed.empty()) {
    message["toolsRemoved"] = std::move(tools_removed);
  }
  session.append_message(std::move(message));
}

} // namespace

void ensure_selection(session::Session& session, std::string_view provider, std::string_view model,
                      std::string_view thinking_level) {
  const SelectionState state = read_selection(session);
  if (!state.has_model || state.provider != provider || state.model != model) {
    session.append_model_change(std::string{provider}, std::string{model});
  }
  if (!state.has_thinking || state.thinking != thinking_level) {
    session.append_thinking_level(std::string{thinking_level});
  }
}

void ensure_system_prompt(session::Session& session, const Prompt& prompt,
                          const std::vector<provider::ToolSpec>& tools) {
  const SystemState state = read_system_state(session);

  Json patch = Json::object();
  Json tools_added = Json::array();
  Json tools_removed = Json::array();

  if (!state.found) {
    for (const auto& [name, value] : prompt.sections) {
      patch[name] = value;
    }
    for (const auto& spec : tools) {
      tools_added.push_back(tool_spec_json(spec));
    }
    append_system_message(session, std::move(patch), std::move(tools_added), Json::array());
    return;
  }

  // 只追加变化的 section；被删除的 section 用 null 表示。
  for (const auto& [name, value] : prompt.sections) {
    if (!state.sections.contains(name) || state.sections[name] != value) {
      patch[name] = value;
    }
  }
  for (auto it = state.sections.begin(); it != state.sections.end(); ++it) {
    const bool still_present = prompt.find(it.key()) != nullptr;
    if (!still_present) {
      patch[it.key()] = nullptr;
    }
  }

  for (const auto& spec : tools) {
    const Json value = tool_spec_json(spec);
    const auto it = state.tools.find(spec.name);
    if (it == state.tools.end() || it->second != value) {
      tools_added.push_back(value);
    }
  }

  for (const auto& [name, value] : state.tools) {
    (void)value;
    const bool still_present =
        std::any_of(tools.begin(), tools.end(),
                    [&](const provider::ToolSpec& spec) { return spec.name == name; });
    if (!still_present) {
      tools_removed.push_back(name);
    }
  }

  if (patch.empty() && tools_added.empty() && tools_removed.empty()) {
    return;
  }
  append_system_message(session, std::move(patch), std::move(tools_added),
                        std::move(tools_removed));
}

std::vector<std::string> session_tool_names(const session::Session& session) {
  const SystemState state = read_system_state(session);
  std::vector<std::string> names;
  names.reserve(state.tools.size());
  for (const auto& [name, value] : state.tools) {
    (void)value;
    names.push_back(name);
  }
  std::sort(names.begin(), names.end());
  return names;
}

} // namespace pi::context
