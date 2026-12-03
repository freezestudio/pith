#include "tool/fs.hpp"

#include "base/fs.hpp"
#include "platform/fsutil.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace pi::tool {

namespace {

constexpr std::uintmax_t kMaxTextFileSize = 50ULL * 1024 * 1024;

std::filesystem::path home_directory() { return platform::home_dir(); }

} // namespace

std::filesystem::path resolve_path(std::string_view raw, const std::filesystem::path& cwd) {
  std::string text{raw};
  const auto home = home_directory();
  if (text == "~") {
    text = fs::to_utf8(home);
  } else if (text.size() >= 2 && text[0] == '~' && (text[1] == '/' || text[1] == '\\')) {
    text = fs::to_utf8(home) + text.substr(1);
  }

  std::filesystem::path path = fs::from_utf8(text);
  if (path.is_relative()) {
    path = cwd.empty() ? std::filesystem::current_path() / path : cwd / path;
  }
  return path.lexically_normal();
}

Result<std::string> read_text_file(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return fail("文件不存在: " + path.native());
  }
  if (std::filesystem::is_directory(path, ec)) {
    return fail("路径是目录: " + path.native());
  }
  // /dev/zero、FIFO、socket 等 file_size 为 0 且可能无限读/阻塞，
  // 统一拒绝，避免 read/grep 被合法参数拖死。
  if (!std::filesystem::is_regular_file(path, ec)) {
    return fail("不是普通文件: " + path.native());
  }

  const auto size = std::filesystem::file_size(path, ec);
  if (ec) {
    return fail("无法读取文件大小: " + path.native());
  }
  if (size > kMaxTextFileSize) {
    return fail("文件过大（" + std::to_string(size) + " 字节）: " + path.native());
  }

  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return fail("无法打开文件: " + path.native());
  }

  std::string data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  if (!in.good() && !in.eof()) {
    return fail("读取文件失败: " + path.native());
  }
  return data;
}

namespace {

Result<void> write_all(int fd, std::string_view content) {
  std::size_t offset = 0;
  while (offset < content.size()) {
    const ssize_t written = ::write(fd, content.data() + offset, content.size() - offset);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      return fail(std::string{"写入失败: "} + std::strerror(errno));
    }
    offset += static_cast<std::size_t>(written);
  }
  return {};
}

// workspace 模式：从 root 开始逐级 openat(O_NOFOLLOW)，在同一个 fd 树上
// 创建目录并写最终文件。即使检查与写入之间目录被换成指向外部的符号链接，
// 也只会得到 ELOOP/ENOTDIR，不会写到 root 之外。
Result<void> write_text_confined(const std::filesystem::path& path, std::string_view content,
                                 const std::filesystem::path& root) {
  std::error_code ec;
  std::filesystem::path root_abs = std::filesystem::weakly_canonical(root, ec);
  if (ec) {
    root_abs = std::filesystem::absolute(root, ec);
    if (ec) {
      return fail("无法解析工作区路径: " + root.native());
    }
  }
  std::filesystem::path target = std::filesystem::weakly_canonical(path, ec);
  if (ec) {
    target = std::filesystem::absolute(path);
  }
  const std::filesystem::path relative = target.lexically_relative(root_abs);
  if (relative.empty() || relative == "." || relative.is_absolute() ||
      *relative.begin() == "..") {
    return fail("sandbox: 路径不在工作区内: " + path.native());
  }

  int dir_fd = ::open(root_abs.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dir_fd < 0) {
    return fail("无法打开工作区目录: " + root_abs.native() + ": " + std::strerror(errno));
  }

  Result<void> outcome;
  auto it = relative.begin();
  for (; it != relative.end(); ++it) {
    const std::string name = pi::fs::to_string(*it);
    if (name.empty() || name == ".") {
      continue;
    }
    if (name == "..") {
      outcome = fail("sandbox: 路径包含 ..: " + path.native());
      break;
    }
    const bool last = std::next(it) == relative.end();
    if (!last) {
      int next_fd = ::openat(dir_fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (next_fd < 0 && errno == ENOENT) {
        if (::mkdirat(dir_fd, name.c_str(), 0755) != 0 && errno != EEXIST) {
          outcome = fail("无法创建目录 " + name + ": " + std::strerror(errno));
          break;
        }
        next_fd = ::openat(dir_fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      }
      if (next_fd < 0) {
        outcome = fail("sandbox: 拒绝进入非目录/符号链接 " + name + ": " + std::strerror(errno));
        break;
      }
      ::close(dir_fd);
      dir_fd = next_fd;
      continue;
    }

    int file_fd = ::openat(dir_fd, name.c_str(), O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (file_fd < 0) {
      outcome = fail("无法写入文件 " + path.native() + ": " + std::strerror(errno));
      break;
    }
    if (::ftruncate(file_fd, 0) != 0) {
      outcome = fail("无法截断文件 " + path.native() + ": " + std::strerror(errno));
    } else {
      outcome = write_all(file_fd, content);
    }
    if (::close(file_fd) != 0 && outcome) {
      outcome = fail("关闭文件失败: " + path.native() + ": " + std::strerror(errno));
    }
    break;
  }

  if (dir_fd >= 0) {
    ::close(dir_fd);
  }
  if (outcome) {
    return outcome;
  }
  return {};
}

} // namespace

Result<void> write_text_file(const std::filesystem::path& path, std::string_view content,
                             const SandboxConfig& sandbox) {
  if (sandbox_enabled(sandbox)) {
    return write_text_confined(path, content, sandbox.root);
  }

  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return fail("无法创建目录 " + path.parent_path().native() + ": " + ec.message());
    }
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return fail("无法写入文件: " + path.native());
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.flush();
  if (!out) {
    return fail("写入文件失败: " + path.native());
  }
  return {};
}

namespace {

std::vector<std::string_view> split_lines_for_counting(std::string_view text) {
  std::vector<std::string_view> lines;
  if (text.empty()) {
    return lines;
  }
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t end = text.find('\n', start);
    if (end == std::string_view::npos) {
      lines.push_back(text.substr(start));
      break;
    }
    lines.push_back(text.substr(start, end - start));
    start = end + 1;
    if (start == text.size()) {
      break;
    }
  }
  return lines;
}

std::string join_lines(const std::vector<std::string_view>& lines, std::size_t start,
                       std::size_t count) {
  std::string out;
  for (std::size_t i = start; i < start + count && i < lines.size(); ++i) {
    if (i != start) {
      out.push_back('\n');
    }
    out.append(lines[i]);
  }
  return out;
}

} // namespace

TruncatedHead truncate_head(std::string_view text, std::size_t max_lines, std::size_t max_bytes) {
  const std::vector<std::string_view> lines = split_lines_for_counting(text);
  TruncatedHead result;
  result.total_lines = lines.size();
  result.total_bytes = text.size();

  if (lines.size() <= max_lines && text.size() <= max_bytes) {
    result.content = std::string{text};
    result.output_lines = lines.size();
    result.output_bytes = text.size();
    return result;
  }

  result.truncated = true;

  if (!lines.empty() && lines.front().size() > max_bytes) {
    result.truncated_by = "bytes";
    result.first_line_exceeds_limit = true;
    return result;
  }

  std::size_t output_bytes = 0;
  std::size_t output_lines = 0;
  result.truncated_by = "lines";
  for (std::size_t i = 0; i < lines.size() && i < max_lines; ++i) {
    const std::size_t line_bytes = lines[i].size() + (i > 0 ? 1 : 0);
    if (output_bytes + line_bytes > max_bytes) {
      result.truncated_by = "bytes";
      break;
    }
    output_bytes += line_bytes;
    ++output_lines;
  }
  if (output_lines >= max_lines && output_bytes <= max_bytes) {
    result.truncated_by = "lines";
  }

  result.content = join_lines(lines, 0, output_lines);
  result.output_lines = output_lines;
  result.output_bytes = output_bytes;
  return result;
}

TruncatedHead truncate_tail(std::string_view text, std::size_t max_lines, std::size_t max_bytes) {
  const std::vector<std::string_view> lines = split_lines_for_counting(text);
  TruncatedHead result;
  result.total_lines = lines.size();
  result.total_bytes = text.size();

  if (lines.size() <= max_lines && text.size() <= max_bytes) {
    result.content = std::string{text};
    result.output_lines = lines.size();
    result.output_bytes = text.size();
    return result;
  }

  result.truncated = true;
  result.truncated_by = "lines";

  std::vector<std::string_view> taken;
  std::size_t output_bytes = 0;
  std::string partial;
  for (std::size_t i = lines.size(); i > 0 && taken.size() < max_lines; --i) {
    const std::string_view line = lines[i - 1];
    const std::size_t line_bytes = line.size() + (taken.empty() ? 0 : 1);
    if (output_bytes + line_bytes > max_bytes) {
      result.truncated_by = "bytes";
      if (taken.empty()) {
        // 单行即超过字节上限：保留该行尾部，并避免切断 UTF-8。
        std::size_t start = line.size() > max_bytes ? line.size() - max_bytes : 0;
        while (start < line.size() && (static_cast<unsigned char>(line[start]) & 0xC0) == 0x80) {
          ++start;
        }
        partial = std::string{line.substr(start)};
        output_bytes = partial.size();
        result.last_line_partial = true;
      }
      break;
    }
    output_bytes += line_bytes;
    taken.push_back(line);
  }

  if (!partial.empty()) {
    result.content = std::move(partial);
    result.output_lines = 1;
  } else {
    std::string content;
    for (auto it = taken.rbegin(); it != taken.rend(); ++it) {
      if (!content.empty()) {
        content.push_back('\n');
      }
      content.append(*it);
    }
    result.content = std::move(content);
    result.output_lines = taken.size();
  }
  result.output_bytes = output_bytes;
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
