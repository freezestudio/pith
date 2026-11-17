#pragma once

// Base64（RFC 4648）编解码：图片、OAuth PKCE、插件签名共用。

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace pi::base {

[[nodiscard]] std::string base64_encode(std::string_view data);

[[nodiscard]] inline std::string base64_encode(std::span<const std::byte> data) {
  return base64_encode(std::string_view{reinterpret_cast<const char*>(data.data()), data.size()});
}

// 严格解码：忽略空白，拒绝非法字符与错误长度。
[[nodiscard]] std::optional<std::string> base64_decode(std::string_view text);

} // namespace pi::base
