#pragma once

// PKCE（RFC 7636）与随机 token：浏览器 OAuth 授权码流程使用。

#include <cstddef>
#include <string>
#include <string_view>

namespace pi::auth {

struct PkcePair {
  // code_verifier：32 字节随机的 base64url（43 字符）。
  std::string verifier;
  // code_challenge = base64url(SHA-256(verifier))，S256 方法。
  std::string challenge;
};

// base64url（RFC 4648 §5）：+/ 换成 -_，去掉尾部 =。
[[nodiscard]] std::string base64url_encode(std::string_view data);

// 加密安全的随机字节（/dev/urandom，失败时回退 std::random_device）。
[[nodiscard]] std::string random_bytes(std::size_t count);

// 随机 token 的 base64url 形式。
[[nodiscard]] std::string random_token(std::size_t byte_count = 32);

// 由已有 verifier 计算 challenge（便于测试与粘贴流程）。
[[nodiscard]] PkcePair pkce_pair_from_verifier(std::string_view verifier);

// 生成新的 verifier/challenge。
[[nodiscard]] PkcePair generate_pkce_pair();

} // namespace pi::auth
