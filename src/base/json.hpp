#pragma once

// 全项目统一的 JSON 类型。
//
// 使用 ordered_json 保留字段插入顺序，便于会话文件/diff 对比。
// 业务层不要直接依赖 nlohmann 的具体类型名。

#include <nlohmann/json.hpp>

#include <string>

namespace pi {

using Json = nlohmann::ordered_json;

// 序列化 JSON。
//
// 工具输出（bash 的原始字节、read 读到的任意文件）、MCP/插件响应和模型
// 输出都可能包含非法 UTF-8；nlohmann 默认的严格模式会抛
// type_error.316，在 agent/session 线程里直接 terminate。统一用 replace
// 把非法字节替换成 U+FFFD，保证序列化不抛异常且结果仍是合法 JSON。
inline std::string dump_json(const Json& value, int indent = -1) {
  return value.dump(indent, ' ', false, Json::error_handler_t::replace);
}

} // namespace pi
