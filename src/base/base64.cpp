#include "base/base64.hpp"

#include <array>
#include <cstdint>

namespace pi::base {

namespace {

constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::optional<std::uint8_t> decode_char(char c) {
  if (c >= 'A' && c <= 'Z') {
    return static_cast<std::uint8_t>(c - 'A');
  }
  if (c >= 'a' && c <= 'z') {
    return static_cast<std::uint8_t>(c - 'a' + 26);
  }
  if (c >= '0' && c <= '9') {
    return static_cast<std::uint8_t>(c - '0' + 52);
  }
  if (c == '+' || c == '-') {
    return 62;
  }
  if (c == '/' || c == '_') {
    return 63;
  }
  return std::nullopt;
}

} // namespace

std::string base64_encode(std::string_view data) {
  std::string out;
  out.reserve(((data.size() + 2) / 3) * 4);
  std::size_t i = 0;
  while (i + 3 <= data.size()) {
    const auto a = static_cast<unsigned char>(data[i]);
    const auto b = static_cast<unsigned char>(data[i + 1]);
    const auto c = static_cast<unsigned char>(data[i + 2]);
    out.push_back(kTable[a >> 2]);
    out.push_back(kTable[((a & 0x03) << 4) | (b >> 4)]);
    out.push_back(kTable[((b & 0x0F) << 2) | (c >> 6)]);
    out.push_back(kTable[c & 0x3F]);
    i += 3;
  }
  const std::size_t rest = data.size() - i;
  if (rest == 1) {
    const auto a = static_cast<unsigned char>(data[i]);
    out.push_back(kTable[a >> 2]);
    out.push_back(kTable[(a & 0x03) << 4]);
    out += "==";
  } else if (rest == 2) {
    const auto a = static_cast<unsigned char>(data[i]);
    const auto b = static_cast<unsigned char>(data[i + 1]);
    out.push_back(kTable[a >> 2]);
    out.push_back(kTable[((a & 0x03) << 4) | (b >> 4)]);
    out.push_back(kTable[(b & 0x0F) << 2]);
    out.push_back('=');
  }
  return out;
}

std::optional<std::string> base64_decode(std::string_view text) {
  std::string clean;
  clean.reserve(text.size());
  for (const char c : text) {
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
      continue;
    }
    clean.push_back(c);
  }
  if (clean.size() % 4 != 0) {
    return std::nullopt;
  }
  std::string out;
  out.reserve((clean.size() / 4) * 3);
  for (std::size_t i = 0; i < clean.size(); i += 4) {
    std::array<std::uint8_t, 4> chunk{};
    std::size_t padding = 0;
    for (std::size_t j = 0; j < 4; ++j) {
      const char c = clean[i + j];
      if (c == '=') {
        // 只允许末尾填充。
        if (i + 4 != clean.size() || j < 2) {
          return std::nullopt;
        }
        ++padding;
        chunk[j] = 0;
        continue;
      }
      if (padding != 0) {
        return std::nullopt;
      }
      const auto value = decode_char(c);
      if (!value) {
        return std::nullopt;
      }
      chunk[j] = *value;
    }
    out.push_back(static_cast<char>((chunk[0] << 2) | (chunk[1] >> 4)));
    if (padding < 2) {
      out.push_back(static_cast<char>(((chunk[1] & 0x0F) << 4) | (chunk[2] >> 2)));
    }
    if (padding < 1) {
      out.push_back(static_cast<char>(((chunk[2] & 0x03) << 6) | chunk[3]));
    }
  }
  return out;
}

} // namespace pi::base
