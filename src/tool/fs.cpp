#include "tool/fs.hpp"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

namespace pi::tool {

namespace {

constexpr std::uintmax_t kMaxTextFileSize = 50ULL * 1024 * 1024;

std::string home_directory() {
  if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
    return home;
  }
  return {};
}

} // namespace

std::filesystem::path resolve_path(std::string_view raw, const std::filesystem::path& cwd) {
  std::string text{raw};
  if (text == "~") {
    text = home_directory();
  } else if (text.size() >= 2 && text[0] == '~' && text[1] == '/') {
    text = home_directory() + text.substr(1);
  }

  std::filesystem::path path{text};
  if (path.is_relative()) {
    path = cwd.empty() ? std::filesystem::current_path() / path : cwd / path;
  }
  return path.lexically_normal();
}

std::string read_text_file(const std::filesystem::path& path, std::string& error) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    error = "文件不存在: " + path.native();
    return {};
  }
  if (std::filesystem::is_directory(path, ec)) {
    error = "路径是目录: " + path.native();
    return {};
  }

  const auto size = std::filesystem::file_size(path, ec);
  if (ec) {
    error = "无法读取文件大小: " + path.native();
    return {};
  }
  if (size > kMaxTextFileSize) {
    error = "文件过大（" + std::to_string(size) + " 字节）: " + path.native();
    return {};
  }

  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "无法打开文件: " + path.native();
    return {};
  }

  std::string data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  if (!in.good() && !in.eof()) {
    error = "读取文件失败: " + path.native();
    return {};
  }
  return data;
}

} // namespace pi::tool
