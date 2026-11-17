#include "tui/external_editor.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace pi::tui {

namespace {

std::string shell_quote(const std::string& text) {
  std::string out = "'";
  for (char c : text) {
    if (c == '\'') {
      out += "'\\''";
    } else {
      out.push_back(c);
    }
  }
  out.push_back('\'');
  return out;
}

std::string trim_trailing(std::string text) {
  // 统一 CRLF/CR 为 '\n'，再去掉末尾换行；保留内部换行（多行编辑器）。
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      if (i + 1 < text.size() && text[i + 1] == '\n') {
        ++i;
      }
      out.push_back('\n');
    } else {
      out.push_back(text[i]);
    }
  }
  while (!out.empty() && out.back() == '\n') {
    out.pop_back();
  }
  return out;
}

} // namespace

Result<std::string> edit_externally(std::string_view initial) {
  const char* visual = std::getenv("VISUAL");
  const char* editor = std::getenv("EDITOR");
  const char* command = (visual != nullptr && *visual != '\0')
                            ? visual
                            : ((editor != nullptr && *editor != '\0') ? editor : nullptr);
  if (command == nullptr) {
    return fail("未设置 $VISUAL 或 $EDITOR");
  }

  std::string pattern = (std::filesystem::temp_directory_path() / "pith-edit-XXXXXX").native();
  std::vector<char> buffer(pattern.begin(), pattern.end());
  buffer.push_back('\0');
  const int fd = ::mkstemp(buffer.data());
  if (fd < 0) {
    return fail("无法创建临时文件");
  }
  const std::string path{buffer.data()};
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(initial.data(), static_cast<std::streamsize>(initial.size()));
    out.put('\n');
  }
  ::close(fd);

  const std::string shell_command = std::string{command} + " " + shell_quote(path);
  const int status = std::system(shell_command.c_str());

  std::ifstream in(path, std::ios::binary);
  std::string text;
  if (in) {
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);

  if (status != 0) {
    return fail("编辑器退出码 " +
                std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : status));
  }
  return trim_trailing(std::move(text));
}

} // namespace pi::tui
