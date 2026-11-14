#include "cli/file_args.hpp"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

namespace pi::cli {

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

std::optional<std::string> expand_file_args(const std::vector<std::string>& files,
                                            const std::filesystem::path& cwd, std::string& error) {
  std::string out;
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
      error = "文件不存在: " + absolute.string();
      return std::nullopt;
    }
    const auto size = std::filesystem::file_size(absolute, ec);
    if (ec) {
      error = "无法读取文件大小: " + absolute.string();
      return std::nullopt;
    }
    if (size == 0) {
      continue;
    }

    std::ifstream in(absolute, std::ios::binary);
    if (!in) {
      error = "无法读取文件: " + absolute.string();
      return std::nullopt;
    }
    std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (content.find('\0') != std::string::npos) {
      error = "暂不支持二进制或图片 @file: " + absolute.string();
      return std::nullopt;
    }
    // 去掉 UTF-8 BOM。
    if (content.size() >= 3 && static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
      content.erase(0, 3);
    }

    out += "<file name=\"" + absolute.string() + "\">\n";
    out += content;
    out += "\n</file>\n";
  }
  return out;
}

} // namespace pi::cli
