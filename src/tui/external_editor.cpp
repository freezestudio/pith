#include "tui/external_editor.hpp"

#include "base/fs.hpp"
#include "platform/child_process.hpp"
#include "platform/fsutil.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace pi::tui {

namespace {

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

  auto temp = platform::make_temp_file("pith-edit-");
  if (!temp) {
    return fail(temp.error().message);
  }
  const std::filesystem::path path = *temp;
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(initial.data(), static_cast<std::streamsize>(initial.size()));
    out.put('\n');
  }

  const std::string shell_command =
      std::string{command} + " " + platform::shell_quote(fs::to_utf8(path));
  const auto status = platform::run_shell_command(shell_command, true);

  std::ifstream in(path, std::ios::binary);
  std::string text;
  if (in) {
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);

  if (!status || *status != 0) {
    return fail("编辑器退出码 " + std::to_string(status ? *status : -1));
  }
  return trim_trailing(std::move(text));
}

} // namespace pi::tui
