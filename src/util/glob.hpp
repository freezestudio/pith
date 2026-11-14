#pragma once

// 简单通配匹配：`*` 任意串、`?` 单字符。纯函数。

#include <string_view>

namespace pi::util {

[[nodiscard]] bool glob_match(std::string_view pattern, std::string_view text);

} // namespace pi::util
