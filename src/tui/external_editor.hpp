#pragma once

// 外部编辑器：把当前输入写入临时文件，调用 $VISUAL/$EDITOR，再读回。

#include "base/error.hpp"

#include <string>
#include <string_view>

namespace pi::tui {

// 返回编辑后的文本（换行会被折叠为空格）。
[[nodiscard]] Result<std::string> edit_externally(std::string_view initial);

} // namespace pi::tui
