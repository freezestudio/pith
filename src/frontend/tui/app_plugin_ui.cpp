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

std::optional<provider::Json> App::intercept_plugin_event(std::string_view event,
                                                          const provider::Json& payload) {
  if (!runtime_.plugins) {
    return std::optional<provider::Json>{payload};
  }
  plugin::SessionEventResult result = runtime_.plugins->intercept_session_event(event, payload);
  if (!result.allow) {
    emit_line(paint("\u2717 " + result.reason, c_error()));
    return std::nullopt;
  }
  return result.payload;
}

Result<provider::Json> App::handle_plugin_ui_request(const provider::Json& request) {
  const std::string kind = request.value("kind", "");
  if (kind != "confirm" && kind != "select" && kind != "input") {
    return fail("不支持的插件 UI 请求: " + kind);
  }
  // 串行化：第二个插件 UI 请求会等前一个对话结束，而不是覆盖状态。
  std::lock_guard serial(plugin_ui_serial_mutex_);
  report_status("blocked", kind == "confirm" ? "permission" : "question",
                request.value("title", request.value("text", "插件请求")));
  notify_plugins("ui_prompt_start", provider::Json{{"kind", kind}});
  if (kind == "confirm") {
    const std::string text = request.value("text", "插件请求确认");
    const bool allowed = confirm_tool_call("plugin", request, text, &shell_abort_);
    report_status(running_.load(std::memory_order_relaxed) ? "working" : "idle");
    notify_plugins("ui_prompt_end", provider::Json{{"kind", kind}, {"cancelled", !allowed}});
    return provider::Json{{"value", allowed}};
  }

  std::int64_t timeout_ms = 0;
  if (const auto value = request.find("timeout");
      value != request.end() && value->is_number_integer()) {
    timeout_ms = std::max<std::int64_t>(0, value->get<std::int64_t>());
  }

  {
    std::lock_guard lock(io_);
    plugin_ui_ = PluginUiState{};
    plugin_ui_.active = true;
    plugin_ui_.select = kind == "select";
    plugin_ui_.title = request.value("title", request.value("text", "插件请求"));
    plugin_ui_.input = request.value("value", "");
    plugin_ui_.multiple = request.value("multiple", false);
    plugin_ui_.search = request.value("search", false);
    if (plugin_ui_.select) {
      plugin_ui_.items = parse_items(request);
      if (plugin_ui_.items.empty()) {
        plugin_ui_.active = false;
        report_status(running_.load(std::memory_order_relaxed) ? "working" : "idle");
        notify_plugins("ui_prompt_end",
                       provider::Json{{"kind", kind}, {"cancelled", true}});
        return fail("select 请求缺少 items");
      }
      plugin_ui_.visible = plugin_ui_.items;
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
  bool timed_out = false;
  {
    std::unique_lock wait(plugin_ui_mutex_);
    const auto deadline = timeout_ms > 0
                              ? std::chrono::steady_clock::now() +
                                    std::chrono::milliseconds(timeout_ms)
                              : std::chrono::steady_clock::time_point::max();
    while (!plugin_ui_done_) {
      if (std::chrono::steady_clock::now() >= deadline) {
        timed_out = true;
        break;
      }
      plugin_ui_cv_.wait_for(wait, std::chrono::milliseconds(50));
    }
    if (timed_out) {
      answer = fail("插件 UI 请求超时");
    } else {
      answer = std::move(plugin_ui_answer_);
    }
  }
  plugin_ui_pending_.store(false, std::memory_order_relaxed);
  {
    std::lock_guard lock(io_);
    plugin_ui_.active = false;
  }
  // 超时/外部取消也要让主线程擦掉残留对话框。
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();
  report_status(running_.load(std::memory_order_relaxed) ? "working" : "idle");
  notify_plugins("ui_prompt_end",
                 provider::Json{{"kind", kind}, {"cancelled", !answer.has_value()}});
  return answer;
}

void App::handle_plugin_ui_key(const Key& key) {
  PluginUiDecision decision;
  {
    std::lock_guard lock(io_);
    decision = apply_plugin_ui_key(plugin_ui_, key);
  }
  if (decision.kind == PluginUiDecision::Kind::None) {
    draw_footer();
    return;
  }

  {
    std::lock_guard lock(plugin_ui_mutex_);
    if (decision.kind == PluginUiDecision::Kind::Cancel) {
      plugin_ui_answer_ = fail("用户取消");
    } else if (decision.multiple) {
      plugin_ui_answer_ = provider::Json{{"values", std::move(decision.values)}};
    } else {
      plugin_ui_answer_ = provider::Json{{"value", std::move(decision.value)}};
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
