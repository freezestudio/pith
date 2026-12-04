#include "cli/sandbox_cli.hpp"

#include "base/fs.hpp"
#include "platform/appcontainer.hpp"
#include "platform/child_process.hpp"
#include "platform/sandbox.hpp"

#include <cstdio>
#include <string_view>

namespace pi::cli {

namespace {

constexpr const char* kUsage = "用法:\n"
                               "  pith sandbox status     # 显示 Windows 沙箱后端\n"
                               "  pith sandbox cleanup    # 删除当前用户的 AppContainer profile\n"
                               "  pith sandbox revoke <path>  # 从路径 ACL 移除 AppContainer 授权\n"
                               "  pith sandbox exec <command> # 在当前工作区的沙箱内执行命令\n";

} // namespace

int run_sandbox_command(int argc, char** argv) {
  if (argc < 2 || std::string_view{argv[1]} == "--help" || std::string_view{argv[1]} == "-h") {
    std::fputs(kUsage, stdout);
    return argc < 2 ? 2 : 0;
  }
  const std::string_view command{argv[1]};
  if (command == "status") {
    const std::string backend = pi::platform::write_sandbox_backend();
    std::printf("backend: %s\n", backend.c_str());
    if (backend == "appcontainer") {
      std::puts("shell: cmd");
      std::puts("note: workspace sandbox restricts writes to the workspace");
    }
    return 0;
  }
  if (command == "cleanup") {
    if (pi::platform::AppContainer::remove_profile()) {
      std::puts("AppContainer profile removed");
      return 0;
    }
    std::puts("No AppContainer profile removed (unsupported platform or not found)");
    return 0;
  }
  if (command == "exec") {
    if (argc < 3) {
      std::fputs("pith: sandbox exec 需要命令", stderr);
      std::fputc(10, stderr);
      return 2;
    }
    const std::string shell_command = argv[2];
    const std::string backend = pi::platform::write_sandbox_backend();
    pi::platform::SpawnOptions options;
    if (backend == "appcontainer") {
      const pi::platform::ShellConfig shell = pi::platform::sandbox_shell();
      options.program = shell.program;
      options.args = shell.args;
      options.args.push_back(shell_command);
      options.sandbox_root = std::filesystem::current_path();
      options.read_roots = pi::platform::sandbox_read_paths();
      const std::string sandbox_path = pi::platform::sandbox_path_env(options.read_roots);
      if (!sandbox_path.empty()) {
        options.env.push_back({"PATH", sandbox_path});
      }
    } else {
      options = pi::platform::shell_spawn_options(shell_command, std::filesystem::current_path(), true);
    }
    options.merge_stderr = true;
    options.new_process_group = true;
    auto spawned = pi::platform::ChildProcess::spawn(options);
    if (!spawned) {
      std::fprintf(stderr, "pith: %s\n", spawned.error().message.c_str());
      return 1;
    }
    char buffer[8192];
    while (true) {
      const auto n = (*spawned)->read_some(buffer, sizeof(buffer), 50);
      if (!n.has_value()) {
        continue;
      }
      if (*n == 0) {
        break;
      }
      std::fwrite(buffer, 1, *n, stdout);
    }
    std::fflush(stdout);
    const int code = (*spawned)->wait();
    return code < 0 ? 1 : code;
  }
  if (command == "revoke") {
    if (argc < 3) {
      std::fputs("pith: sandbox revoke 需要路径", stderr); std::fputc(10, stderr);
      return 2;
    }
    const std::filesystem::path target = pi::fs::from_utf8(argv[2]);
    if (pi::platform::AppContainer::revoke_workspace_access(target)) {
      std::printf("removed AppContainer ACE: %s\n", pi::fs::to_utf8(target).c_str());
      return 0;
    }
    std::printf("no AppContainer ACE removed: %s\n", pi::fs::to_utf8(target).c_str());
    return 0;
  }
  std::fprintf(stderr, "pith: 未知 sandbox 命令: %s\n%s", std::string{command}.c_str(), kUsage);
  return 2;
}

} // namespace pi::cli
