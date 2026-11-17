#include "pith/plugin/plugin_v1.h"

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

void* create(const pith_host_api_v1* host) {
  if (host == nullptr || host->register_tool == nullptr) {
    return nullptr;
  }
  const char* spec =
      R"json({"name":"native_echo","description":"Native echo","parameters":{"type":"object","properties":{"text":{"type":"string"}}}})json";
  if (host->register_tool(spec, host->user) != 0) {
    return nullptr;
  }
  return reinterpret_cast<void*>(1);
}

void destroy(void*) {}

int on_event(void*, const char*, const char*) { return 0; }

char* call_tool(void*, const char* name, const char* arguments_json) {
  if (name == nullptr || std::string{name} != "native_echo") {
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

extern "C" const pith_plugin_v1* pith_plugin_entry_v1() { return &kPlugin; }
