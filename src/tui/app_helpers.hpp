#pragma once

// TUI 内部纯函数（裁剪、宽度、格式化、文本提取）。
//
// 只依赖 base，不依赖 App 或终端状态，便于单测与多 TU 复用。

#include "base/json.hpp"

#include <cstddef>
#include <string>
#include <string_view>

namespace pi::tui::detail {

inline constexpr const char* kReset = "\x1b[0m";
inline constexpr std::size_t kMaxTranscriptLines = 5000;

// 按码点裁剪，避免切断 UTF-8；超长追加省略号。
[[nodiscard]] std::string clip(std::string_view text, std::size_t max_chars);

// 按终端显示宽度裁剪。
[[nodiscard]] std::string clip_display(std::string_view text, std::size_t max_width);

// 按显示宽度裁剪，保留 ANSI 序列。
[[nodiscard]] std::string crop_ansi(std::string_view text, std::size_t max_width);

// 把换行/制表符替换为空格。
[[nodiscard]] std::string one_line(std::string_view text);

// 按可见列截取 [start_col, end_col)，跨列字符整体保留。
[[nodiscard]] std::string slice_columns(std::string_view text, std::size_t start_col,
                                        std::size_t end_col);

[[nodiscard]] std::string shell_quote(std::string_view text);

// 本地时间 YYYYMMDD-HHMMSS。
[[nodiscard]] std::string local_timestamp();

// 提取 message.content 中的文本块。
[[nodiscard]] std::string message_text(const Json& message);

[[nodiscard]] std::string trim_copy(std::string_view text);
[[nodiscard]] std::string lower_copy(std::string_view text);

[[nodiscard]] bool is_thinking_level(std::string_view level);
// 用户 thinking 级别 → provider effort。
[[nodiscard]] std::string provider_effort(std::string_view level);

} // namespace pi::tui::detail
