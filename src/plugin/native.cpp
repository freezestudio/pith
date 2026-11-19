#include "plugin/native.hpp"

#include "base/crypto.hpp"

#include <dlfcn.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <cstdlib>
#include <cstring>
#include <string>

namespace pi::plugin {

namespace {

void host_log(int level, const char* message, void* user) {
  (void)user;
  const char* prefix = level >= PITH_LOG_ERROR   ? "pith plugin error: "
                       : level >= PITH_LOG_WARN  ? "pith plugin warn: "
                       : level >= PITH_LOG_INFO  ? "pith plugin: "
                                                 : "pith plugin debug: ";
  std::fprintf(stderr, "%s%s\n", prefix, message == nullptr ? "" : message);
}

int host_register_tool(const char* spec_json, void* user) {
  auto* plugin = static_cast<NativePlugin*>(user);
  if (plugin == nullptr || spec_json == nullptr) {
    return -1;
  }
  auto parsed = agent::Json::parse(spec_json, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    return -1;
  }
  // 通过 friend/Impl 访问；这里调用公有 helper。
  return plugin->register_tool_spec(parsed);
}

char* host_ui_request(const char* request_json, void* user) {
  auto* plugin = static_cast<NativePlugin*>(user);
  if (plugin == nullptr || request_json == nullptr) {
    return nullptr;
  }
  auto request = agent::Json::parse(request_json, nullptr, false);
  if (request.is_discarded() || !request.is_object()) {
    return nullptr;
  }
  auto result = plugin->handle_ui(request);
  if (!result) {
    return nullptr;
  }
  const std::string text = result->dump();
  char* out = static_cast<char*>(std::malloc(text.size() + 1));
  if (out == nullptr) {
    return nullptr;
  }
  std::memcpy(out, text.data(), text.size());
  out[text.size()] = '\0';
  return out;
}

class NativeTool final : public agent::Tool {
public:
  NativeTool(std::shared_ptr<NativePlugin> plugin, PluginToolSpec spec)
      : plugin_(std::move(plugin)), spec_(std::move(spec)) {}

  [[nodiscard]] std::string_view name() const noexcept override { return spec_.name; }
  [[nodiscard]] std::string_view description() const noexcept override {
    return spec_.description;
  }
  [[nodiscard]] agent::Json parameters() const override { return spec_.parameters; }

  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override {
    (void)context;
    return plugin_->call_tool(spec_.name, arguments);
  }

private:
  std::shared_ptr<NativePlugin> plugin_;
  PluginToolSpec spec_;
};

} // namespace

// 公有/内部辅助：注册工具 spec。
int NativePlugin::register_tool_spec(const agent::Json& spec) {
  if (!tool_capable_) {
    return -1;
  }
  PluginToolSpec tool;
  tool.name = spec.value("name", "");
  tool.description = spec.value("description", "");
  if (spec.contains("parameters") && spec["parameters"].is_object()) {
    tool.parameters = spec["parameters"];
  }
  if (tool.name.empty()) {
    return -1;
  }
  for (const auto& existing : tools_) {
    if (existing->name() == tool.name) {
      return -1;
    }
  }
  tools_.push_back(std::make_shared<NativeTool>(shared_from_this(), std::move(tool)));
  return 0;
}

agent::ToolResult NativePlugin::call_tool(const std::string& name, const agent::Json& arguments) {
  if (api_ == nullptr || instance_ == nullptr || api_->call_tool == nullptr) {
    return agent::ToolResult{"插件工具不可用", true, agent::Json::object()};
  }
  char* output = api_->call_tool(instance_, name.c_str(), arguments.dump().c_str());
  if (output == nullptr) {
    return agent::ToolResult{"插件工具返回空结果", true, agent::Json::object()};
  }
  std::string text{output};
  if (api_->free_string != nullptr) {
    api_->free_string(output);
  }
  auto parsed = agent::Json::parse(text, nullptr, false);
  if (!parsed.is_discarded() && parsed.is_object()) {
    const std::string body = parsed.value("output", "");
    const bool is_error = parsed.value("isError", false);
    agent::Json details = agent::Json::object();
    if (parsed.contains("details") && parsed["details"].is_object()) {
      details = parsed["details"];
    }
    return agent::ToolResult{body.empty() ? text : body, is_error, std::move(details)};
  }
  return agent::ToolResult{std::move(text), false, agent::Json::object()};
}

NativePlugin::~NativePlugin() { destroy(); }

Result<std::shared_ptr<NativePlugin>>
NativePlugin::load(const PluginManifest& manifest, std::vector<std::string>& warnings) {
  const std::filesystem::path& library = manifest.library;
  if (!manifest.sha256.empty()) {
    std::ifstream in(library, std::ios::binary);
    if (!in) {
      return fail("无法读取插件文件: " + library.native());
    }
    const std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const std::string actual = crypto::sha256_hex(bytes);
    if (actual != manifest.sha256) {
      return fail("插件文件哈希不匹配: " + library.native());
    }
  }
  void* handle = ::dlopen(library.native().c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    return fail("加载插件失败: " + library.native() + ": " +
                (::dlerror() == nullptr ? "unknown" : ::dlerror()));
  }
  auto* entry = reinterpret_cast<pith_plugin_entry_fn>(
      ::dlsym(handle, PITH_PLUGIN_ENTRY_SYMBOL));
  if (entry == nullptr) {
    ::dlclose(handle);
    return fail("插件缺少入口 " + std::string{PITH_PLUGIN_ENTRY_SYMBOL} + ": " +
                library.native());
  }
  const pith_plugin_v1* api = entry();
  if (api == nullptr || api->abi_version != PITH_PLUGIN_API_VERSION) {
    ::dlclose(handle);
    return fail("插件 ABI 不兼容: " + library.native());
  }
  auto plugin = std::shared_ptr<NativePlugin>(new NativePlugin());
  plugin->name_ = manifest.name;
  plugin->events_ = manifest.events;
  plugin->tool_capable_ = has_capability(manifest, "tool");
  plugin->ui_capable_ = has_capability(manifest, "ui");
  plugin->event_capable_ = has_capability(manifest, "event");
  plugin->handle_ = handle;
  plugin->api_ = api;

  pith_host_api_v1 host{};
  host.abi_version = PITH_PLUGIN_API_VERSION;
  host.user = plugin.get();
  host.log = host_log;
  host.register_tool = host_register_tool;
  host.ui_request = host_ui_request;
  plugin->host_ = host;

  if (api->create == nullptr) {
    warnings.push_back("插件 " + library.native() + " 缺少 create");
    return fail("插件缺少 create");
  }
  plugin->instance_ = api->create(&plugin->host_);
  if (plugin->instance_ == nullptr) {
    ::dlclose(handle);
    return fail("插件 create 返回空: " + library.native());
  }
  return plugin;
}

void NativePlugin::set_ui_handler(UiHandler handler) { ui_handler_ = std::move(handler); }

bool NativePlugin::wants_event(std::string_view event) const {
  if (events_.empty()) {
    return true;
  }
  for (const auto& pattern : events_) {
    if (event_matches(pattern, event)) {
      return true;
    }
  }
  return false;
}

int NativePlugin::dispatch_event(std::string_view event, const Json& payload) {
  if (!event_capable_ || !wants_event(event) || api_ == nullptr || instance_ == nullptr ||
      api_->on_event == nullptr) {
    return 0;
  }
  const std::string name{event};
  return api_->on_event(instance_, name.c_str(), payload.dump().c_str());
}

Result<Json> NativePlugin::handle_ui(const Json& request) const {
  if (!ui_capable_) {
    return fail("插件未声明 ui capability");
  }
  if (!ui_handler_) {
    return fail("UI 不可用");
  }
  return ui_handler_(request);
}

void NativePlugin::destroy() {
  if (api_ != nullptr && instance_ != nullptr && api_->destroy != nullptr) {
    api_->destroy(instance_);
  }
  instance_ = nullptr;
  tools_.clear();
  if (handle_ != nullptr) {
    ::dlclose(handle_);
    handle_ = nullptr;
  }
}

} // namespace pi::plugin
