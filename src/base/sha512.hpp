#pragma once

// 自包含 SHA-512（Ed25519 依赖，避免引入 OpenSSL）。

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace pi::crypto {

using Digest512 = std::array<std::uint8_t, 64>;

[[nodiscard]] Digest512 sha512(std::string_view data);

[[nodiscard]] inline Digest512 sha512(std::span<const std::byte> data) {
  return sha512(std::string_view{reinterpret_cast<const char*>(data.data()), data.size()});
}

[[nodiscard]] std::string hex(const Digest512& digest);

[[nodiscard]] std::string sha512_hex(std::string_view data);

} // namespace pi::crypto
