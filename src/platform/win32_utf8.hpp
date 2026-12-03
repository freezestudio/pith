#pragma once

// Windows UTF-8 ↔ UTF-16 转换的内部工具。
// 只在 src/platform/*.cpp 的 _WIN32 分支里使用；POSIX 构建不参与。

#if defined(_WIN32)

#include <windows.h>

#include <string>
#include <string_view>

namespace pi::platform::detail {

[[nodiscard]] inline std::wstring to_wide(std::string_view utf8) {
  if (utf8.empty()) {
    return {};
  }
  const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) {
    return {};
  }
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                        static_cast<int>(utf8.size()), wide.data(), length);
  return wide;
}

[[nodiscard]] inline std::string from_wide(std::wstring_view wide) {
  if (wide.empty()) {
    return {};
  }
  const int length = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
  if (length <= 0) {
    return {};
  }
  std::string utf8(static_cast<std::size_t>(length), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), length,
                        nullptr, nullptr);
  return utf8;
}

[[nodiscard]] inline std::string from_wide(const wchar_t* text) {
  return text == nullptr ? std::string{} : from_wide(std::wstring_view{text});
}

} // namespace pi::platform::detail

#endif // _WIN32
