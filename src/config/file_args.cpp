#include "config/file_args.hpp"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

namespace pi::config {

namespace {

std::filesystem::path expand_home(std::string_view value) {
  if (value.empty() || value.front() != '~') {
    return std::filesystem::path{std::string{value}};
  }
  if (value.size() > 1 && value[1] != '/') {
    return std::filesystem::path{std::string{value}};
  }
  const char* home = std::getenv("HOME");
  if (home == nullptr) {
    return std::filesystem::path{std::string{value}};
  }
  return std::filesystem::path{home} / std::string{value.substr(value.size() > 1 ? 2 : 1)};
}

} // namespace

std::optional<FileArgsResult> expand_file_args(const std::vector<std::string>& files,
                                               const std::filesystem::path& cwd,
                                               std::string& error) {
  FileArgsResult out;
  for (const auto& raw : files) {
    std::filesystem::path path = expand_home(raw);
    if (path.is_relative()) {
      path = cwd / path;
    }
    std::error_code ec;
    const auto absolute = std::filesystem::absolute(path, ec);
    if (ec) {
      error = "无法解析文件路径: " + raw;
      return std::nullopt;
    }
    if (!std::filesystem::is_regular_file(absolute, ec) || ec) {
      error = "文件不存在: " + absolute.native();
      return std::nullopt;
    }
    const auto size = std::filesystem::file_size(absolute, ec);
    if (ec) {
      error = "无法读取文件大小: " + absolute.native();
      return std::nullopt;
    }
    if (size == 0) {
      continue;
    }
    if (base::detect_image_mime(absolute).has_value()) {
      if (out.images.size() >= 8) {
        error = "一次最多附加 8 张图片";
        return std::nullopt;
      }
      auto image = base::read_image_file(absolute, error);
      if (!image) {
        return std::nullopt;
      }
      out.images.push_back(std::move(*image));
      continue;
    }

    std::ifstream in(absolute, std::ios::binary);
    if (!in) {
      error = "无法读取文件: " + absolute.native();
      return std::nullopt;
    }
    std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (content.find('\0') != std::string::npos) {
      error = "不支持二进制文件（图片请使用 png/jpeg/gif/webp）: " + absolute.native();
      return std::nullopt;
    }
    // 去掉 UTF-8 BOM。
    if (content.size() >= 3 && static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
      content.erase(0, 3);
    }

    out.text += "<file name=\"" + absolute.native() + "\">\n";
    out.text += content;
    out.text += "\n</file>\n";
  }
  return out;
}

} // namespace pi::config
