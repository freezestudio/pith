#include "base/base64.hpp"
#include "base/ed25519.hpp"
#include "base/sha512.hpp"

#include <array>
#include <cstdio>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

std::string from_hex(std::string_view text) {
  std::string out;
  out.reserve(text.size() / 2);
  for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
    unsigned value = 0;
    std::sscanf(std::string{text.substr(i, 2)}.c_str(), "%2x", &value);
    out.push_back(static_cast<char>(value));
  }
  return out;
}

std::string to_hex(std::string_view data) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(data.size() * 2);
  for (const char c : data) {
    const auto byte = static_cast<unsigned char>(c);
    out.push_back(kHex[byte >> 4]);
    out.push_back(kHex[byte & 0x0F]);
  }
  return out;
}

pi::crypto::Ed25519PublicKey key_from_hex(std::string_view text) {
  pi::crypto::Ed25519PublicKey key{};
  const std::string bytes = from_hex(text);
  for (std::size_t i = 0; i < key.size() && i < bytes.size(); ++i) {
    key[i] = static_cast<std::uint8_t>(bytes[i]);
  }
  return key;
}

pi::crypto::Ed25519Signature signature_from_hex(std::string_view text) {
  pi::crypto::Ed25519Signature signature{};
  const std::string bytes = from_hex(text);
  for (std::size_t i = 0; i < signature.size() && i < bytes.size(); ++i) {
    signature[i] = static_cast<std::uint8_t>(bytes[i]);
  }
  return signature;
}

void test_sha512() {
  check(pi::crypto::sha512_hex("") ==
            "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
            "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e",
        "sha512: 空串");
  check(pi::crypto::sha512_hex("abc") ==
            "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
            "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
        "sha512: abc");
  // 跨块边界（>128 字节）。
  const std::string long_text(200, 'a');
  check(pi::crypto::sha512_hex(long_text).size() == 128, "sha512: 长输入");
}

void test_base64() {
  check(pi::base::base64_encode("") == "", "base64: 空");
  check(pi::base::base64_encode("f") == "Zg==", "base64: 1 字节");
  check(pi::base::base64_encode("fo") == "Zm8=", "base64: 2 字节");
  check(pi::base::base64_encode("foo") == "Zm9v", "base64: 3 字节");
  check(pi::base::base64_encode("foobar") == "Zm9vYmFy", "base64: 6 字节");

  const auto decoded = pi::base::base64_decode("Zm9vYmFy");
  check(decoded.has_value() && *decoded == "foobar", "base64: 解码");
  const auto padded = pi::base::base64_decode("Zg==");
  check(padded.has_value() && *padded == "f", "base64: 填充解码");
  check(!pi::base::base64_decode("Zm9").has_value(), "base64: 拒绝错误长度");
  check(!pi::base::base64_decode("Zm9v!").has_value(), "base64: 拒绝非法字符");

  std::string binary;
  for (int i = 0; i < 256; ++i) {
    binary.push_back(static_cast<char>(i));
  }
  const auto roundtrip = pi::base::base64_decode(pi::base::base64_encode(binary));
  check(roundtrip.has_value() && *roundtrip == binary, "base64: 二进制往返");
}

void test_ed25519_rfc8032() {
  // RFC 8032 §7.1 TEST 1：空消息。
  const std::string seed1 = from_hex(
      "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
  const auto pair1 = pi::crypto::ed25519_keypair(seed1);
  check(to_hex(std::string_view{reinterpret_cast<const char*>(pair1.public_key.data()), 32}) ==
            "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
        "ed25519: 公钥派生");
  const auto signature1 = pi::crypto::ed25519_sign("", seed1);
  check(to_hex(std::string_view{reinterpret_cast<const char*>(signature1.data()), 64}) ==
            "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
            "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
        "ed25519: 空消息签名");
  check(pi::crypto::ed25519_verify(pair1.public_key, "", signature1), "ed25519: 空消息验签");

  // TEST 2：单字节消息。
  const std::string seed2 = from_hex(
      "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb");
  const std::string message2 = from_hex("72");
  const auto signature2 = pi::crypto::ed25519_sign(message2, seed2);
  check(to_hex(std::string_view{reinterpret_cast<const char*>(signature2.data()), 64}) ==
            "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
            "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00",
        "ed25519: 单字节签名");
  const auto public2 = pi::crypto::ed25519_public_key(seed2);
  check(pi::crypto::ed25519_verify(public2, message2, signature2), "ed25519: 单字节验签");
  check(!pi::crypto::ed25519_verify(public2, "s", signature2), "ed25519: 篡改消息失败");

  auto tampered = signature2;
  tampered[0] ^= 1;
  check(!pi::crypto::ed25519_verify(public2, message2, tampered), "ed25519: 篡改签名失败");

  // 随机性：不同消息产生不同签名，且往返一致。
  const std::string long_message(4096, 'p');
  const auto signature3 = pi::crypto::ed25519_sign(long_message, seed2);
  check(pi::crypto::ed25519_verify(public2, long_message, signature3), "ed25519: 长消息验签");
  check(signature3 != signature2, "ed25519: 签名随消息变化");

  // 非法公钥（非曲线点）必须拒绝而不是崩溃。
  const auto invalid_key = key_from_hex(
      "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff");
  check(!pi::crypto::ed25519_verify(invalid_key, "", signature_from_hex(
                                                       "00")),
        "ed25519: 非法公钥拒绝");
}

} // namespace

int main() {
  test_sha512();
  test_base64();
  test_ed25519_rfc8032();
  if (g_failures != 0) {
    std::fprintf(stderr, "crypto: %d 项失败\n", g_failures);
    return 1;
  }
  std::printf("crypto: all checks passed\n");
  return 0;
}
