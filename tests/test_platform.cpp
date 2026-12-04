#include "base/fs.hpp"
#include "platform/child_process.hpp"
#include "platform/clipboard.hpp"
#include "platform/process.hpp"
#include "platform/sandbox.hpp"

#if defined(_WIN32)
#include <windows.h>
#endif

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

struct RunResult {
  int exit_code = -1;
  std::string output;
  std::string error;
};

RunResult run(const pi::platform::SpawnOptions& options) {
  RunResult result;
  auto spawned = pi::platform::ChildProcess::spawn(options);
  if (!spawned) {
    result.error = spawned.error().message;
    return result;
  }
  char buffer[512];
  while (true) {
    const auto n = (*spawned)->read_some(buffer, sizeof(buffer), 10000);
    if (!n.has_value() || *n == 0) {
      break;
    }
    result.output.append(buffer, *n);
  }
  result.exit_code = (*spawned)->wait();
  return result;
}

#if defined(_WIN32)
bool sandbox_path_probe() {
  const auto base = std::filesystem::temp_directory_path() /
                    ("pith-sandbox-paths-" + std::to_string(pi::platform::process_id()));
  const auto first = base / "工具 one";
  const auto second = base / "tool-two";
  std::filesystem::create_directories(first);
  std::filesystem::create_directories(second);
  pi::platform::set_env("PITH_SANDBOX_READ_PATHS",
                        pi::fs::to_utf8(first) + ";" + pi::fs::to_utf8(second));
  const auto roots = pi::platform::sandbox_read_paths();
  bool ok = roots.size() == 2 && roots[0] == first && roots[1] == second;
  const std::string path = pi::platform::sandbox_path_env(roots);
  ok = ok && path.find(pi::fs::to_utf8(first)) != std::string::npos &&
       path.find(pi::fs::to_utf8(second)) != std::string::npos;
  pi::platform::unset_env("PITH_SANDBOX_READ_PATHS");
  std::error_code ec;
  std::filesystem::remove_all(base, ec);
  return ok;
}

bool clipboard_dib_probe() {
  BITMAPINFOHEADER header{};
  header.biSize = sizeof(header);
  header.biWidth = 2;
  header.biHeight = 2;
  header.biPlanes = 1;
  header.biBitCount = 24;
  header.biCompression = BI_RGB;
  const std::size_t pixels = 16;
  HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, sizeof(header) + pixels);
  if (memory == nullptr) {
    return false;
  }
  auto* data = static_cast<unsigned char*>(::GlobalLock(memory));
  std::memcpy(data, &header, sizeof(header));
  std::memset(data + sizeof(header), 0, pixels);
  ::GlobalUnlock(memory);
  if (::OpenClipboard(nullptr) == 0) {
    // CI/无交互桌面环境可能没有剪贴板；跳过而不是误判失败。
    ::GlobalFree(memory);
    std::fputs("SKIP: clipboard unavailable", stderr); std::fputc(10, stderr);
    return true;
  }
  ::EmptyClipboard();
  const bool owned = ::SetClipboardData(CF_DIB, memory) != nullptr;
  ::CloseClipboard();
  if (!owned) {
    ::GlobalFree(memory);
    std::fputs("SKIP: clipboard write unavailable", stderr); std::fputc(10, stderr);
    return true;
  }
  auto png = pi::platform::read_clipboard_image_bytes();
  const bool ok = png && png->size() > 8 && static_cast<unsigned char>((*png)[0]) == 0x89 &&
                  (*png)[1] == 'P' && (*png)[2] == 'N' && (*png)[3] == 'G';
  if (::OpenClipboard(nullptr) != 0) {
    ::EmptyClipboard();
    ::CloseClipboard();
  }
  return ok;
}
#endif

} // namespace

int main() {
  auto echo = run(pi::platform::shell_spawn_options("echo pith-platform-probe"));
  if (echo.exit_code != 0 || echo.output.find("pith-platform-probe") == std::string::npos) {
    std::fprintf(stderr, "echo probe failed: %s\n", echo.error.c_str());
    return 1;
  }

  const auto shell = pi::platform::default_shell();
  std::string env_command;
  if (shell.display_name == "cmd") {
    env_command = "echo %PITH_TEST_ENV%";
  } else if (shell.display_name == "pwsh" || shell.display_name == "powershell") {
    env_command = "$env:PITH_TEST_ENV";
  } else {
    env_command = "printf %s \"$PITH_TEST_ENV\"";
  }
  auto env_options = pi::platform::shell_spawn_options(env_command);
  env_options.env.push_back({"PITH_TEST_ENV", "pith-env-ok"});
  auto env = run(env_options);
  if (env.exit_code != 0 || env.output.find("pith-env-ok") == std::string::npos) {
    std::fprintf(stderr, "env probe failed: exit=%d output=%s %s\n", env.exit_code,
                 env.output.c_str(), env.error.c_str());
    return 1;
  }

#if defined(_WIN32)
  if (!sandbox_path_probe()) {
    std::fprintf(stderr, "sandbox read paths probe failed\n");
    return 1;
  }
  if (!clipboard_dib_probe()) {
    std::fprintf(stderr, "clipboard DIB -> PNG probe failed\n");
    return 1;
  }
#endif

  std::printf("platform: shell + env + sandbox paths + clipboard ok (%s)\n",
              shell.display_name.c_str());
  return 0;
}
