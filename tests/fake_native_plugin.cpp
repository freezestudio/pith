#include "pith/plugin/plugin_v1.h"

#include "base/json.hpp"

#include <cstdlib>
#include <cstring>
#include <string>

namespace {

char* dup_string(const std::string& text) {
  char* out = static_cast<char*>(std::malloc(text.size() + 1));
  if (out == nullptr) {
    return nullptr;
  }
  std::memcpy(out, text.data(), text.size());
  out[text.size()] = '\0';
  return out;
}

const pith_host_api_v1* g_host = nullptr;

void* create(const pith_host_api_v1* host) {
  if (host == nullptr || host->register_tool == nullptr) {
    return nullptr;
  }
  g_host = host;
  const char* echo =
      R"json({"name":"native_echo","description":"Native echo","parameters":{"type":"object","properties":{"text":{"type":"string"}}}})json";
  const char* ask =
      R"json({"name":"native_ask","description":"Native UI","parameters":{"type":"object"}})json";
  if (host->register_tool(echo, host->user) != 0 ||
      host->register_tool(ask, host->user) != 0) {
    return nullptr;
  }
  return reinterpret_cast<void*>(1);
}

void destroy(void*) {}

// 对 session_before_new 返回 1 表示否决，用于验证 native 插件拦截。
int on_event(void*, const char* event, const char* payload_json) {
  if (event == nullptr) {
    return 0;
  }
  const std::string name{event};
  if (name == "session_before_new") {
    return 1;
  }
  if (name == "session_before_switch" && payload_json != nullptr) {
    const std::string payload{payload_json};
    if (payload.find("blocked") != std::string::npos) {
      return 1;
    }
  }
  return 0;
}

char* call_tool(void*, const char* name, const char* arguments_json) {
  if (name == nullptr) {
    return nullptr;
  }
  if (std::string{name} == "native_ask") {
    char* reply = g_host == nullptr ? nullptr : g_host->ui_request(
        R"({"kind":"confirm","text":"ok?"})", g_host->user);
    std::string value = "no-reply";
    if (reply != nullptr) {
      std::string text{reply};
      std::free(reply);
      const auto parsed = pi::Json::parse(text, nullptr, false);
      if (parsed.is_object() && parsed.contains("value")) {
        value = parsed["value"].get<std::string>();
      }
    }
    return dup_string(std::string{R"({"output":"native-ui: )"} + value + R"(","isError":false})");
  }
  if (std::string{name} != "native_echo") {
    return nullptr;
  }
  std::string arguments = arguments_json == nullptr ? "{}" : arguments_json;
  return dup_string(std::string{R"({"output":"native: )"} + arguments + R"(","isError":false})");
}

void free_string(char* text) { std::free(text); }

const pith_plugin_v1 kPlugin = {
    PITH_PLUGIN_API_VERSION,
    "native-demo",
    "1.0.0",
    create,
    destroy,
    on_event,
    call_tool,
    free_string,
};

} // namespace

extern "C" PITH_PLUGIN_EXPORT const pith_plugin_v1* pith_plugin_entry_v1() { return &kPlugin; }
