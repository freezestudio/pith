#pragma once

// 进程内插件：dlopen + C ABI v1。
//
// 插件通过 host.register_tool 注册工具；宿主在 call_tool 时回调插件。

#include "tool_api/tool.hpp"
#include "plugin/host.hpp"
#include "plugin/manifest.hpp"
#include "pith/plugin/plugin_v1.h"

#include <memory>
#include <filesystem>
#include <string>
#include <vector>

namespace pi::platform {
class DynamicLibrary;
}

namespace pi::plugin {

class NativePlugin : public std::enable_shared_from_this<NativePlugin> {
public:
  ~NativePlugin();
  NativePlugin(const NativePlugin&) = delete;
  NativePlugin& operator=(const NativePlugin&) = delete;

  [[nodiscard]] static Result<std::shared_ptr<NativePlugin>>
  load(const PluginManifest& manifest, std::vector<std::string>& warnings);

  [[nodiscard]] const std::vector<std::shared_ptr<agent::Tool>>& tools() const noexcept {
    return tools_;
  }
  [[nodiscard]] bool event_capable() const noexcept { return event_capable_; }
  [[nodiscard]] bool wants_event(std::string_view event) const;
  [[nodiscard]] const std::string& name() const noexcept { return name_; }
  void set_ui_handler(UiHandler handler);
  [[nodiscard]] Result<Json> handle_ui(const Json& request) const;
  // 转发事件；返回 0 表示继续，>0 表示对可拦截事件的否决。
  int dispatch_event(std::string_view event, const Json& payload);
  void destroy();

  // 供 host 回调与 NativeTool 使用。
  int register_tool_spec(const agent::Json& spec);
  [[nodiscard]] agent::ToolResult call_tool(const std::string& name,
                                            const agent::Json& arguments);

private:
  NativePlugin() = default;
  struct Impl;

  std::unique_ptr<platform::DynamicLibrary> library_;
  const pith_plugin_v1* api_ = nullptr;
  void* instance_ = nullptr;
  pith_host_api_v1 host_{};
  UiHandler ui_handler_;
  std::string name_;
  std::vector<std::string> events_;
  bool tool_capable_ = false;
  bool ui_capable_ = false;
  bool event_capable_ = false;
  std::vector<std::shared_ptr<agent::Tool>> tools_;
};

} // namespace pi::plugin
