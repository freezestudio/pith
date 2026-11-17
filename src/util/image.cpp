#include "util/image.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <system_error>

namespace pi::util {

namespace {

std::string lower(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

std::optional<std::string> mime_from_extension(const std::filesystem::path& path) {
  const std::string ext = lower(path.extension().string());
  if (ext == ".png") {
    return "image/png";
  }
  if (ext == ".jpg" || ext == ".jpeg") {
    return "image/jpeg";
  }
  if (ext == ".gif") {
    return "image/gif";
  }
  if (ext == ".webp") {
    return "image/webp";
  }
  return std::nullopt;
}

std::optional<std::string> mime_from_magic(std::string_view head) {
  const auto byte = [&](std::size_t index) -> unsigned char {
    return index < head.size() ? static_cast<unsigned char>(head[index]) : 0;
  };
  if (head.size() >= 8 && byte(0) == 0x89 && byte(1) == 0x50 && byte(2) == 0x4E &&
      byte(3) == 0x47 && byte(4) == 0x0D && byte(5) == 0x0A && byte(6) == 0x1A && byte(7) == 0x0A) {
    return "image/png";
  }
  if (head.size() >= 3 && byte(0) == 0xFF && byte(1) == 0xD8 && byte(2) == 0xFF) {
    return "image/jpeg";
  }
  if (head.size() >= 6 && head.substr(0, 6) == "GIF87a") {
    return "image/gif";
  }
  if (head.size() >= 6 && head.substr(0, 6) == "GIF89a") {
    return "image/gif";
  }
  if (head.size() >= 12 && head.substr(0, 4) == "RIFF" && head.substr(8, 4) == "WEBP") {
    return "image/webp";
  }
  return std::nullopt;
}

} // namespace

std::string base64_encode(std::string_view data) {
  static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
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

std::optional<std::string> detect_image_mime_bytes(std::string_view bytes) {
  return mime_from_magic(bytes.substr(0, std::min<std::size_t>(bytes.size(), 16)));
}

std::optional<std::string> detect_image_mime(const std::filesystem::path& path) {
  if (auto mime = mime_from_extension(path)) {
    return mime;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  char buffer[16] = {};
  in.read(buffer, sizeof(buffer));
  const std::size_t n = static_cast<std::size_t>(in.gcount());
  return mime_from_magic(std::string_view{buffer, n});
}

std::optional<ImageAttachment> read_image_file(const std::filesystem::path& path,
                                               std::string& error, std::size_t max_bytes) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    error = "文件不存在: " + path.string();
    return std::nullopt;
  }
  const auto size = std::filesystem::file_size(path, ec);
  if (ec) {
    error = "无法读取文件大小: " + path.string();
    return std::nullopt;
  }
  if (size > max_bytes) {
    error = "图片过大（" + std::to_string(size) + " 字节，上限 " + std::to_string(max_bytes) +
            "）: " + path.string();
    return std::nullopt;
  }
  const auto mime = detect_image_mime(path);
  if (!mime) {
    error = "不支持的图片格式: " + path.string();
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "无法读取图片: " + path.string();
    return std::nullopt;
  }
  std::string data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  if (!in.good() && !in.eof()) {
    error = "读取图片失败: " + path.string();
    return std::nullopt;
  }
  ImageAttachment attachment;
  attachment.mime = *mime;
  attachment.bytes = data.size();
  attachment.base64 = base64_encode(data);
  return attachment;
}

} // namespace pi::util
