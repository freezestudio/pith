#include "base/utf8.hpp"

#include <cstdint>

namespace pi::utf8 {
namespace {

constexpr char32_t kReplacement = 0xFFFD;

bool is_continuation(unsigned char b) noexcept {
  return (b & 0xC0U) == 0x80U;
}

// 组合字符 / 零宽字符：不占列
bool is_zero_width(char32_t cp) noexcept {
  return (cp >= 0x0300 && cp <= 0x036F) || // 组合变音
         (cp >= 0x1AB0 && cp <= 0x1AFF) || // 组合变音扩展
         (cp >= 0x1DC0 && cp <= 0x1DFF) || // 组合变音补充
         (cp >= 0x20D0 && cp <= 0x20FF) || // 组合符号
         (cp >= 0xFE00 && cp <= 0xFE0F) || // 变体选择符
         (cp >= 0xFE20 && cp <= 0xFE2F) || // 组合半符号
         cp == 0x200B || cp == 0x200C || cp == 0x200D || cp == 0xFEFF;
}

// East Asian Wide / Fullwidth 常用区间
bool is_wide(char32_t cp) noexcept {
  return (cp >= 0x1100 && cp <= 0x115F) ||   // 韩文字母
         (cp >= 0x2E80 && cp <= 0x303E) ||   // CJK 部首/标点
         (cp >= 0x3041 && cp <= 0x33FF) ||   // 假名/CJK 兼容
         (cp >= 0x3400 && cp <= 0x4DBF) ||   // CJK 扩展 A
         (cp >= 0x4E00 && cp <= 0x9FFF) ||   // CJK 统一表意
         (cp >= 0xA000 && cp <= 0xA4CF) ||   // 彝文
         (cp >= 0xAC00 && cp <= 0xD7A3) ||   // 韩文音节
         (cp >= 0xF900 && cp <= 0xFAFF) ||   // CJK 兼容表意
         (cp >= 0xFE10 && cp <= 0xFE19) ||   // 竖排标点
         (cp >= 0xFE30 && cp <= 0xFE6F) ||   // CJK 兼容形式
         (cp >= 0xFF00 && cp <= 0xFF60) ||   // 全角形式
         (cp >= 0xFFE0 && cp <= 0xFFE6) ||   // 全角符号
         (cp >= 0x1F300 && cp <= 0x1F64F) || // emoji
         (cp >= 0x1F900 && cp <= 0x1F9FF) || // emoji 补充
         (cp >= 0x20000 && cp <= 0x3FFFD);   // CJK 扩展 B+
}

} // namespace

Decoded decode(std::string_view s, std::size_t i) noexcept {
  if (i >= s.size()) {
    return {kReplacement, 1};
  }
  const auto b0 = static_cast<unsigned char>(s[i]);

  if (b0 < 0x80U) {
    return {b0, 1};
  }

  std::size_t need = 0;
  char32_t cp = 0;
  if ((b0 & 0xE0U) == 0xC0U) {
    need = 1;
    cp = b0 & 0x1FU;
  } else if ((b0 & 0xF0U) == 0xE0U) {
    need = 2;
    cp = b0 & 0x0FU;
  } else if ((b0 & 0xF8U) == 0xF0U) {
    need = 3;
    cp = b0 & 0x07U;
  } else {
    return {kReplacement, 1};
  }

  if (i + need >= s.size()) {
    return {kReplacement, 1};
  }
  for (std::size_t k = 1; k <= need; ++k) {
    const auto b = static_cast<unsigned char>(s[i + k]);
    if (!is_continuation(b)) {
      return {kReplacement, 1};
    }
    cp = (cp << 6U) | (b & 0x3FU);
  }

  // 过短编码 / 代理区 / 越界
  constexpr char32_t kMin[] = {0x80, 0x800, 0x10000};
  if (cp < kMin[need - 1] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
    return {kReplacement, 1};
  }

  return {cp, need + 1};
}

int codepoint_width(char32_t cp) noexcept {
  if (cp == 0 || cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) {
    return 0; // 控制字符不占列
  }
  if (is_zero_width(cp)) {
    return 0;
  }
  return is_wide(cp) ? 2 : 1;
}

std::size_t codepoint_count(std::string_view s) noexcept {
  std::size_t i = 0;
  std::size_t n = 0;
  while (i < s.size()) {
    i += decode(s, i).length;
    ++n;
  }
  return n;
}

std::size_t display_width(std::string_view s) noexcept {
  std::size_t width = 0;
  std::size_t i = 0;
  while (i < s.size()) {
    const auto d = decode(s, i);
    width += static_cast<std::size_t>(codepoint_width(d.codepoint));
    i += d.length;
  }
  return width;
}

std::size_t prev_codepoint(std::string_view s, std::size_t i) noexcept {
  if (i == 0 || i > s.size()) {
    return 0;
  }
  --i;
  // 跳过 UTF-8 续字节（10xxxxxx）。
  while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) {
    --i;
  }
  return i;
}

std::size_t next_codepoint(std::string_view s, std::size_t i) noexcept {
  if (i >= s.size()) {
    return s.size();
  }
  const std::size_t next = i + decode(s, i).length;
  return next > s.size() ? s.size() : next;
}

} // namespace pi::utf8
