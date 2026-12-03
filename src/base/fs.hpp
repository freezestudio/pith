#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace pi::fs {

// 路径与 UTF-8 的边界转换。
//
// 约定：业务代码里的 std::string 一律是 UTF-8。POSIX 的原生路径就是字节串，
// Windows 的原生路径是 UTF-16，path::u8string() 负责 U16↔U8。因此除
// src/platform/ 外禁止直接使用 path::native()/string()/generic_string()。
//
// to_string/to_generic_string 保留为旧调用点的兼容名，语义已修正为 UTF-8
// （此前 Windows 分支返回的是 ANSI 窄编码）。
[[nodiscard]] inline std::string to_utf8(const std::filesystem::path& p) {
#if defined(_WIN32)
  const std::u8string text = p.u8string();
  return std::string{reinterpret_cast<const char*>(text.data()), text.size()};
#else
  // POSIX：native() 未被 P2845 弃用，且就是本项目约定的 UTF-8 字节串。
  return p.native();
#endif
}

[[nodiscard]] inline std::string to_generic_utf8(const std::filesystem::path& p) {
#if defined(_WIN32)
  const std::u8string text = p.generic_u8string();
  return std::string{reinterpret_cast<const char*>(text.data()), text.size()};
#elif defined(__cpp_lib_format_path) && __cpp_lib_format_path >= 202506L
  return p.generic_native_encoded_string();
#else
  return p.generic_string();
#endif
}

[[nodiscard]] inline std::filesystem::path from_utf8(std::string_view text) {
#if defined(_WIN32)
  if (text.empty()) {
    return {};
  }
  return std::filesystem::path{std::u8string{
      reinterpret_cast<const char8_t*>(text.data()), text.size()}};
#else
  return std::filesystem::path{std::string{text}};
#endif
}

inline std::string to_string(const std::filesystem::path& p) {
  return to_utf8(p);
}

inline std::string to_generic_string(const std::filesystem::path& p) {
  return to_generic_utf8(p);
}

} // namespace pi::fs
