#pragma once

// 工具 schema：provider 请求与 tool registry 共用。
//
// 放在 base 是为了避免 tool_api 反向依赖 provider。

#include "base/json.hpp"

#include <string>

namespace pi {

struct ToolSpec {
  std::string name;
  std::string description;
  Json parameters = Json::object();
};

} // namespace pi
