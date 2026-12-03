#pragma once

#include <filesystem>
#include <string>

namespace pi::fs {

// C++26（P2845）弃用了 std::filesystem::path::string()/generic_string()，
// GCC 17 起在 -Werror 下会直接构建失败；C++23 还没有替代接口。
// 统一走这两个 helper，语义与旧接口一致（native 窄字符编码）。
inline std::string to_string(const std::filesystem::path& p) {
#if defined(__cpp_lib_format_path) && __cpp_lib_format_path >= 202506L
  return p.native_encoded_string();
#else
  return p.string();
#endif
}

inline std::string to_generic_string(const std::filesystem::path& p) {
#if defined(__cpp_lib_format_path) && __cpp_lib_format_path >= 202506L
  return p.generic_native_encoded_string();
#else
  return p.generic_string();
#endif
}

} // namespace pi::fs
