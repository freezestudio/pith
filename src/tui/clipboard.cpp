#include "tui/clipboard.hpp"

#include <sys/wait.h>

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace pi::tui {

namespace {

bool run_command(const std::string& command, std::string_view text) {
  FILE* pipe = ::popen(command.c_str(), "w");
  if (pipe == nullptr) {
    return false;
  }
  const std::size_t written = text.empty() ? 0 : std::fwrite(text.data(), 1, text.size(), pipe);
  const int status = ::pclose(pipe);
  if (written != text.size() || status < 0) {
    return false;
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

} // namespace

bool copy_to_clipboard(std::string_view text, std::string& error) {
  std::vector<std::string> candidates;
  if (const char* override_command = std::getenv("PITH_CLIPBOARD_CMD");
      override_command != nullptr && *override_command != '\0') {
    candidates.emplace_back(override_command);
  } else {
#if defined(__APPLE__)
    candidates = {"pbcopy"};
#else
    candidates = {"wl-copy", "xclip -selection clipboard", "xsel --clipboard --input"};
#endif
  }

  for (const auto& command : candidates) {
    if (run_command(command, text)) {
      return true;
    }
  }
  error = candidates.empty() ? "没有可用的剪贴板命令" : "剪贴板命令失败: " + candidates.front();
  return false;
}

} // namespace pi::tui
