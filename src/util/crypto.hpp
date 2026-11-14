#pragma once

// 自包含 SHA-256 / HMAC-SHA256（AWS SigV4 使用，避免引入 OpenSSL 依赖）。

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pi::crypto {

using Digest = std::array<std::uint8_t, 32>;

[[nodiscard]] Digest sha256(std::string_view data);
[[nodiscard]] Digest hmac_sha256(std::string_view key, std::string_view data);
[[nodiscard]] std::string hex(const Digest& digest);
[[nodiscard]] std::string sha256_hex(std::string_view data);

} // namespace pi::crypto
