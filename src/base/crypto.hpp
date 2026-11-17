#pragma once

// 自包含 SHA-256 / HMAC-SHA256（AWS SigV4 使用，避免引入 OpenSSL 依赖）。

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace pi::crypto {

using Digest = std::array<std::uint8_t, 32>;

[[nodiscard]] Digest sha256(std::string_view data);
[[nodiscard]] Digest hmac_sha256(std::string_view key, std::string_view data);

[[nodiscard]] inline Digest sha256(std::span<const std::byte> data) {
  return sha256(std::string_view{reinterpret_cast<const char*>(data.data()), data.size()});
}

[[nodiscard]] inline Digest hmac_sha256(std::span<const std::byte> key,
                                        std::span<const std::byte> data) {
  return hmac_sha256(std::string_view{reinterpret_cast<const char*>(key.data()), key.size()},
                     std::string_view{reinterpret_cast<const char*>(data.data()), data.size()});
}

[[nodiscard]] std::string hex(const Digest& digest);
[[nodiscard]] std::string sha256_hex(std::string_view data);

[[nodiscard]] inline std::string sha256_hex(std::span<const std::byte> data) {
  return sha256_hex(std::string_view{reinterpret_cast<const char*>(data.data()), data.size()});
}

} // namespace pi::crypto
