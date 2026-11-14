#pragma once

// UTF-8 解码与终端显示宽度。
//
// 这是 TUI 的地基：所有对齐、裁剪、换行都必须基于"显示宽度"，
// 不能基于字节数或码点数。当前实现覆盖常用区间；后续可无缝替换为
// utf8proc / east-asian-width 完整表。

#include <cstddef>
#include <string_view>

namespace pi::utf8 {

struct Decoded {
  char32_t codepoint;
  std::size_t length; // 消耗的字节数；非法序列为 1
};

// 解码 s[i..] 的第一个码点。非法序列返回 U+FFFD。
[[nodiscard]] Decoded decode(std::string_view s, std::size_t i) noexcept;

// 码点数量（非法字节按 1 个计）。
[[nodiscard]] std::size_t codepoint_count(std::string_view s) noexcept;

// 终端列宽：CJK/emoji 为 2，组合字符为 0，其余为 1。
[[nodiscard]] std::size_t display_width(std::string_view s) noexcept;

// 以字节索引 i（必须位于码点边界）为基准，向前/向后移动一个码点。
[[nodiscard]] std::size_t prev_codepoint(std::string_view s, std::size_t i) noexcept;
[[nodiscard]] std::size_t next_codepoint(std::string_view s, std::size_t i) noexcept;

// 码点本身的列宽（不含上下文）。
[[nodiscard]] int codepoint_width(char32_t cp) noexcept;

} // namespace pi::utf8
