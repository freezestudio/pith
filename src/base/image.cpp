#include "base/image.hpp"

#include "base/fs.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <system_error>

namespace pi::base {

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
  const std::string ext = lower(pi::fs::to_utf8(path.extension()));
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

Result<ImageAttachment> read_image_file(const std::filesystem::path& path,
                                        std::size_t max_bytes) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    return fail("文件不存在: " + pi::fs::to_utf8(path));
  }
  const auto size = std::filesystem::file_size(path, ec);
  if (ec) {
    return fail("无法读取文件大小: " + pi::fs::to_utf8(path));
  }
  if (size > max_bytes) {
    return fail("图片过大（" + std::to_string(size) + " 字节，上限 " +
                std::to_string(max_bytes) + "）: " + pi::fs::to_utf8(path));
  }
  const auto mime = detect_image_mime(path);
  if (!mime) {
    return fail("不支持的图片格式: " + pi::fs::to_utf8(path));
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return fail("无法读取图片: " + pi::fs::to_utf8(path));
  }
  std::string data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  if (!in.good() && !in.eof()) {
    return fail("读取图片失败: " + pi::fs::to_utf8(path));
  }
  ImageAttachment attachment;
  attachment.mime = *mime;
  attachment.bytes = data.size();
  attachment.base64 = base64_encode(data);
  return attachment;
}

} // namespace pi::base
