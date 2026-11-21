#include "auth/pkce.hpp"

#include "base/base64.hpp"
#include "base/crypto.hpp"

#include <fstream>
#include <iterator>
#include <random>

namespace pi::auth {

std::string base64url_encode(std::string_view data) {
  std::string encoded = base::base64_encode(data);
  for (char& c : encoded) {
    if (c == '+') {
      c = '-';
    } else if (c == '/') {
      c = '_';
    }
  }
  while (!encoded.empty() && encoded.back() == '=') {
    encoded.pop_back();
  }
  return encoded;
}

std::string random_bytes(std::size_t count) {
  std::string bytes(count, '\0');
  if (count == 0) {
    return bytes;
  }
  std::ifstream urandom("/dev/urandom", std::ios::binary);
  if (urandom) {
    urandom.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (static_cast<std::size_t>(urandom.gcount()) == bytes.size()) {
      return bytes;
    }
  }
  // 退化路径：random_device 在少数平台上可能不确定，但总比固定值安全。
  std::random_device device;
  for (char& c : bytes) {
    c = static_cast<char>(device() & 0xFF);
  }
  return bytes;
}

std::string random_token(std::size_t byte_count) {
  return base64url_encode(random_bytes(byte_count));
}

PkcePair pkce_pair_from_verifier(std::string_view verifier) {
  PkcePair pair;
  pair.verifier = std::string{verifier};
  const auto digest = crypto::sha256(pair.verifier);
  pair.challenge = base64url_encode(
      std::string_view{reinterpret_cast<const char*>(digest.data()), digest.size()});
  return pair;
}

PkcePair generate_pkce_pair() {
  return pkce_pair_from_verifier(random_token(32));
}

} // namespace pi::auth
