#pragma once

// 外部编辑器：把当前输入写入临时文件，调用 $VISUAL/$EDITOR，再读回。

#include <optional>
#include <string>
#include <string_view>

namespace pi::tui {

// 失败时写 error；成功返回编辑后的文本（换行会被折叠为空格）。
[[nodiscard]] std::optional<std::string> edit_externally(std::string_view initial,
                                                         std::string& error);

} // namespace pi::tui
