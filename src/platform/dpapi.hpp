#pragma once

// 可选凭据加密：Windows DPAPI（CurrentUser）。
//
// 仅用于 `PITH_AUTH_DPAPI=1` 的显式 opt-in；默认 auth.json 仍是 pi 兼容的
// 明文 JSON。POSIX 上 dpapi_available() 返回 false。

#include "base/error.hpp"

#include <string>
#include <string_view>

namespace pi::platform {

[[nodiscard]] bool dpapi_available();

[[nodiscard]] Result<std::string> dpapi_protect(std::string_view plaintext);
[[nodiscard]] Result<std::string> dpapi_unprotect(std::string_view ciphertext);

} // namespace pi::platform
