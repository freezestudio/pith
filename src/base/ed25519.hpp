#pragma once

// 自包含 Ed25519 签名/验签（RFC 8032），用于插件签名校验。
//
// 参考 TweetNaCl 的精简实现；不引入 OpenSSL 依赖。

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace pi::crypto {

using Ed25519PublicKey = std::array<std::uint8_t, 32>;
using Ed25519SecretKey = std::array<std::uint8_t, 32>;
using Ed25519Signature = std::array<std::uint8_t, 64>;

struct Ed25519KeyPair {
  Ed25519PublicKey public_key{};
  Ed25519SecretKey secret_key{};
};

// 从 32 字节种子派生密钥对。
[[nodiscard]] Ed25519KeyPair ed25519_keypair(std::string_view seed);

// 派生公钥（种子 32 字节）。
[[nodiscard]] Ed25519PublicKey ed25519_public_key(std::string_view seed);

[[nodiscard]] Ed25519Signature ed25519_sign(std::string_view message, std::string_view seed);

// 恒定时间比较；签名格式非法或验签失败返回 false。
[[nodiscard]] bool ed25519_verify(const Ed25519PublicKey& public_key, std::string_view message,
                                  const Ed25519Signature& signature);

} // namespace pi::crypto
