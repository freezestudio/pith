#include "tool/fs.hpp"

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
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

TruncatedHead truncate_head(std::string_view text, std::size_t max_bytes) {
  TruncatedHead result;
  result.total_bytes = text.size();
  if (text.size() <= max_bytes) {
    result.content = std::string{text};
    return result;
  }

  result.truncated = true;
  std::size_t cut = max_bytes;
  const std::size_t newline = text.rfind('\n', cut);
  cut = newline == std::string_view::npos ? 0 : newline;
  result.content = std::string{text.substr(0, cut)};
  // 去掉裁剪点前多余的换行，保持与"整行"一致。
  while (!result.content.empty() && result.content.back() == '\n') {
    result.content.pop_back();
  }
  return result;
}

std::string format_size(std::size_t bytes) {
  constexpr double kKiB = 1024.0;
  constexpr double kMiB = 1024.0 * 1024.0;
  char buffer[32];
  if (static_cast<double>(bytes) < kKiB) {
    std::snprintf(buffer, sizeof(buffer), "%zuB", bytes);
  } else if (static_cast<double>(bytes) < kMiB) {
    std::snprintf(buffer, sizeof(buffer), "%.1fKB", static_cast<double>(bytes) / kKiB);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%.1fMB", static_cast<double>(bytes) / kMiB);
  }
  return buffer;
}

std::string truncate_chars(std::string_view text, std::size_t max_chars) {
  std::size_t count = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    // 只在 UTF-8 起始字节处计数，避免切断多字节序列。
    if ((static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) {
      continue;
    }
    if (count == max_chars) {
      return std::string{text.substr(0, i)} + "... [truncated]";
    }
    ++count;
  }
  return std::string{text};
}

} // namespace pi::tool
