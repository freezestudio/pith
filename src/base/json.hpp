#pragma once

// 全项目统一的 JSON 类型。
//
// 使用 ordered_json 保留字段插入顺序，便于会话文件/diff 对比。
// 业务层不要直接依赖 nlohmann 的具体类型名。

#include <nlohmann/json.hpp>

namespace pi {

using Json = nlohmann::ordered_json;

} // namespace pi
