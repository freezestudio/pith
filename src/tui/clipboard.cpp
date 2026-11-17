#include "tui/clipboard.hpp"

#include "base/image.hpp"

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

bool run_capture(const std::string& command, std::string& out) {
  FILE* pipe = ::popen(command.c_str(), "r");
  if (pipe == nullptr) {
    return false;
  }
  char buffer[4096];
  while (true) {
    const std::size_t n = std::fread(buffer, 1, sizeof(buffer), pipe);
    if (n > 0) {
      out.append(buffer, n);
    }
    if (n < sizeof(buffer)) {
      break;
    }
  }
  const int status = ::pclose(pipe);
  return status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0 && !out.empty();
}

std::vector<std::string> text_read_commands() {
  if (const char* override_command = std::getenv("PITH_CLIPBOARD_TEXT_CMD");
      override_command != nullptr && *override_command != '\0') {
    return {override_command};
  }
#if defined(__APPLE__)
  return {"pbpaste"};
#else
  return {"wl-paste --no-newline", "xclip -selection clipboard -o",
          "xsel --clipboard --output"};
#endif
}

std::vector<std::string> image_read_commands() {
  if (const char* override_command = std::getenv("PITH_CLIPBOARD_IMAGE_CMD");
      override_command != nullptr && *override_command != '\0') {
    return {override_command};
  }
#if defined(__APPLE__)
  return {"pngpaste -"};
#else
  return {"wl-paste --no-newline --type image/png",
          "xclip -selection clipboard -t image/png -o"};
#endif
}

} // namespace

std::optional<std::string> read_clipboard_text(std::string& error) {
  for (const auto& command : text_read_commands()) {
    std::string text;
    if (run_capture(command, text)) {
      return text;
    }
  }
  error = "剪贴板没有可用文本或读取命令不可用";
  return std::nullopt;
}

std::optional<ClipboardImage> read_clipboard_image(std::string& error) {
  for (const auto& command : image_read_commands()) {
    std::string bytes;
    if (!run_capture(command, bytes)) {
      continue;
    }
    if (auto mime = pi::base::detect_image_mime_bytes(bytes)) {
      return ClipboardImage{*mime, std::move(bytes)};
    }
  }
  error = "剪贴板没有可用图片或读取命令不可用";
  return std::nullopt;
}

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
