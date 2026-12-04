/*
 * pith plugin C ABI v1（进程内动态库插件）。
 *
 * 设计约束：
 *   - 只跨边界传 C 字符串 / 整数 / 不透明句柄，不传 STL/异常；
 *   - 所有字符串 UTF-8；返回值由插件分配、宿主通过 free_string 释放；
 *   - 跨边界函数不得抛异常；
 *   - 宿主与插件通过 abi_version 握手，ABI 不兼容时拒绝加载。
 *
 * 进程外插件（JSON-RPC over stdio）见 docs/28-插件SDK-v1.md。
 */
#ifndef PITH_PLUGIN_V1_H
#define PITH_PLUGIN_V1_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PITH_PLUGIN_API_VERSION 1u
#define PITH_PLUGIN_ENTRY_SYMBOL "pith_plugin_entry_v1"

/* 插件导出入口必须带这个标记，Windows 上否则 DLL 导出表为空。 */
#if defined(_WIN32)
#define PITH_PLUGIN_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define PITH_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define PITH_PLUGIN_EXPORT
#endif

typedef struct pith_host_api_v1 pith_host_api_v1;
typedef struct pith_plugin_v1 pith_plugin_v1;

enum pith_log_level {
  PITH_LOG_DEBUG = 0,
  PITH_LOG_INFO = 1,
  PITH_LOG_WARN = 2,
  PITH_LOG_ERROR = 3
};

/* 宿主回调；失败返回 NULL 或负数。 */
typedef void (*pith_log_fn)(int level, const char* message, void* user);
typedef int (*pith_register_tool_fn)(const char* spec_json, void* user);
typedef char* (*pith_ui_request_fn)(const char* request_json, void* user);

struct pith_host_api_v1 {
  uint32_t abi_version;
  void* user;
  pith_log_fn log;
  pith_register_tool_fn register_tool;
  pith_ui_request_fn ui_request;
};

struct pith_plugin_v1 {
  uint32_t abi_version;
  const char* name;
  const char* version;

  /* 创建实例；返回 NULL 表示失败。 */
  void* (*create)(const pith_host_api_v1* host);

  /* 销毁实例。 */
  void (*destroy)(void* instance);

  /* 事件通知（tool_call/tool_result/turn_end/...）；返回 0 表示成功。 */
  int (*on_event)(void* instance, const char* event, const char* payload_json);

  /* 执行工具；返回 JSON 或纯文本。返回字符串由插件分配，宿主用 free_string 释放。 */
  char* (*call_tool)(void* instance, const char* name, const char* arguments_json);

  /* 释放本插件分配的字符串。 */
  void (*free_string)(char* text);
};

/* 动态库导出入口。 */
typedef const pith_plugin_v1* (*pith_plugin_entry_fn)(void);

#ifdef __cplusplus
}
#endif

#endif /* PITH_PLUGIN_V1_H */
