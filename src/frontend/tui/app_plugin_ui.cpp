#include "frontend/tui/app.hpp"

#include "tui/app_helpers.hpp"

#include <utility>

namespace pi::tui {

using namespace detail;

namespace {

std::vector<PluginUiItem> parse_items(const provider::Json& request) {
  std::vector<PluginUiItem> items;
  const auto it = request.find("items");
  if (it == request.end() || !it->is_array()) {
    return items;
  }
  for (const auto& item : *it) {
    if (item.is_string()) {
      items.push_back(PluginUiItem{item.get<std::string>(), item.get<std::string>()});
    } else if (item.is_object()) {
      const std::string value = item.value("value", item.value("label", ""));
      if (!value.empty()) {
        items.push_back(PluginUiItem{value, item.value("label", value)});
      }
    }
  }
  return items;
}

} // namespace

void App::notify_plugins(std::string_view event, const provider::Json& payload) {
  if (runtime_.plugins) {
    runtime_.plugins->notify(event, payload);
  }
}

Result<provider::Json> App::handle_plugin_ui_request(const provider::Json& request) {  const std::string kind = request.value("kind", "");
  if (kind == "confirm") {
    const std::string text = request.value("text", "插件请求确认");
    const bool allowed = confirm_tool_call("plugin", request, text, &shell_abort_);
    return provider::Json{{"value", allowed}};
  }
  if (kind != "select" && kind != "input") {
    return fail("不支持的插件 UI 请求: " + kind);
  }

  {
    std::lock_guard lock(io_);
    plugin_ui_ = PluginUiState{};
    plugin_ui_.active = true;
    plugin_ui_.select = kind == "select";
    plugin_ui_.title = request.value("title", request.value("text", "插件请求"));
    plugin_ui_.input = request.value("value", "");
    if (plugin_ui_.select) {
      plugin_ui_.items = parse_items(request);
      if (plugin_ui_.items.empty()) {
        plugin_ui_.active = false;
        return fail("select 请求缺少 items");
      }
    }
  }
  {
    std::lock_guard lock(plugin_ui_mutex_);
    plugin_ui_done_ = false;
    plugin_ui_answer_ = provider::Json::object();
  }
  plugin_ui_pending_.store(true, std::memory_order_relaxed);
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();

  Result<provider::Json> answer;
  {
    std::unique_lock wait(plugin_ui_mutex_);
    while (!plugin_ui_done_) {
      plugin_ui_cv_.wait_for(wait, std::chrono::milliseconds(50));
    }
    answer = std::move(plugin_ui_answer_);
  }
  plugin_ui_pending_.store(false, std::memory_order_relaxed);
  {
    std::lock_guard lock(io_);
    plugin_ui_.active = false;
  }
  return answer;
}

void App::handle_plugin_ui_key(const Key& key) {
  bool decided = false;
  bool cancel = false;
  std::string value;
  {
    std::lock_guard lock(io_);
    if (!plugin_ui_.active) {
      return;
    }
    if (plugin_ui_.select) {
      if (key.kind == Key::Kind::Up || key.kind == Key::Kind::CtrlP) {
        if (!plugin_ui_.items.empty()) {
          plugin_ui_.selected = (plugin_ui_.selected + plugin_ui_.items.size() - 1) %
                                plugin_ui_.items.size();
        }
      } else if (key.kind == Key::Kind::Down || key.kind == Key::Kind::CtrlN ||
                 key.kind == Key::Kind::Tab) {
        if (!plugin_ui_.items.empty()) {
          plugin_ui_.selected = (plugin_ui_.selected + 1) % plugin_ui_.items.size();
        }
      } else if (key.kind == Key::Kind::Enter) {
        if (plugin_ui_.selected < plugin_ui_.items.size()) {
          value = plugin_ui_.items[plugin_ui_.selected].value;
          decided = true;
        }
      } else if (key.kind == Key::Kind::Escape || key.kind == Key::Kind::CtrlC) {
        cancel = true;
        decided = true;
      }
    } else {
      if (key.kind == Key::Kind::Char) {
        plugin_ui_.input += key.text;
      } else if (key.kind == Key::Kind::Backspace && !plugin_ui_.input.empty()) {
        plugin_ui_.input.pop_back();
      } else if (key.kind == Key::Kind::CtrlU) {
        plugin_ui_.input.clear();
      } else if (key.kind == Key::Kind::Enter) {
        value = plugin_ui_.input;
        decided = true;
      } else if (key.kind == Key::Kind::Escape || key.kind == Key::Kind::CtrlC) {
        cancel = true;
        decided = true;
      }
    }
  }
  if (!decided) {
    draw_footer();
    return;
  }

  {
    std::lock_guard lock(plugin_ui_mutex_);
    if (cancel) {
      plugin_ui_answer_ = fail("用户取消");
    } else {
      plugin_ui_answer_ = provider::Json{{"value", std::move(value)}};
    }
    plugin_ui_done_ = true;
  }
  plugin_ui_cv_.notify_all();
  {
    std::lock_guard lock(io_);
    plugin_ui_.active = false;
  }
  prompt_dirty_.store(true, std::memory_order_relaxed);
  draw_footer();
}

} // namespace pi::tui
