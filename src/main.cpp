#include "cli/args.hpp"
#include "base/fs.hpp"
#include "cli/doctor_cli.hpp"
#include "auth/auth.hpp"
#include "cli/mcp_cli.hpp"
#include "cli/migrate.hpp"
#include "cli/plugin_cli.hpp"
#include "cli/run.hpp"
#include "cli/sandbox_cli.hpp"
#include "cli/sign_cli.hpp"
#include "cli/update_cli.hpp"
#include "platform/process.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include "platform/win32_utf8.hpp"

#include <windows.h>

#include <shellapi.h>
#endif

namespace {

using pi::cli::is_subcommand;

int run_subcommand(std::string_view command, int argc, char** argv) {
  if (command == "auth") {
    return pi::auth::run_auth_command(argc, argv);
  }
  if (command == "mcp") {
    return pi::cli::run_mcp_command(argc, argv);
  }
  if (command == "migrate") {
    return pi::cli::run_migrate_command(argc, argv);
  }
  if (command == "plugin") {
    return pi::cli::run_plugin_command(argc, argv);
  }
  if (command == "doctor") {
    return pi::cli::run_doctor_command(argc, argv);
  }
  if (command == "sign" || command == "verify") {
    return pi::cli::run_sign_command(argc, argv);
  }
  if (command == "sandbox") {
    return pi::cli::run_sandbox_command(argc, argv);
  }
  if (command == "update") {
    return pi::cli::run_update_command(argc, argv);
  }
  return 2;
}

// 子命令也接受放在它们前面的 --agent-dir/--cwd：前者转成 PITH_AGENT_DIR，
// 后者切换进程 cwd，避免 `pith --agent-dir X mcp list` 被当成 prompt。
int apply_subcommand_prefix(char** argv, int sub_index) {
  for (int i = 1; i < sub_index; ++i) {
    std::string_view arg{argv[i]};
    std::string value;
    if (arg == "--agent-dir" || arg == "--cwd") {
      if (i + 1 >= sub_index) {
        std::fprintf(stderr, "pith: %.*s 缺少参数\n", static_cast<int>(arg.size()), arg.data());
        return 2;
      }
      value = argv[++i];
    } else if (arg.rfind("--agent-dir=", 0) == 0) {
      value = std::string{arg.substr(std::string_view{"--agent-dir="}.size())};
      arg = "--agent-dir";
    } else if (arg.rfind("--cwd=", 0) == 0) {
      value = std::string{arg.substr(std::string_view{"--cwd="}.size())};
      arg = "--cwd";
    } else {
      std::fprintf(stderr, "pith: 子命令前只支持 --agent-dir/--cwd，收到: %s\n",
                   std::string{arg}.c_str());
      return 2;
    }
    if (arg == "--agent-dir") {
      std::error_code ec;
      const auto absolute = std::filesystem::absolute(pi::fs::from_utf8(value), ec);
      const std::string resolved = ec ? value : pi::fs::to_utf8(absolute);
      pi::platform::set_env("PITH_AGENT_DIR", resolved);
    } else {
      std::error_code ec;
      std::filesystem::current_path(pi::fs::from_utf8(value), ec);
      if (ec) {
        std::fprintf(stderr, "pith: 无法切换目录 %s: %s\n", value.c_str(), ec.message().c_str());
        return 2;
      }
    }
  }
  return 0;
}

} // namespace

int pith_main(int argc, char** argv) {
  // 写插件/子进程管道时避免 SIGPIPE 直接终止进程；按 EPIPE 处理。
  pi::platform::ignore_broken_pipe();

  int sub_index = -1;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg{argv[i]};
    if (is_subcommand(arg)) {
      sub_index = i;
      break;
    }
    if (arg == "--agent-dir" || arg == "--cwd") {
      if (i + 1 >= argc) {
        break; // 交给常规参数解析报告缺参数
      }
      ++i;
      continue;
    }
    if (arg.rfind("--agent-dir=", 0) == 0 || arg.rfind("--cwd=", 0) == 0) {
      continue;
    }
    break;
  }
  if (sub_index > 0) {
    if (sub_index > 1) {
      const int applied = apply_subcommand_prefix(argv, sub_index);
      if (applied != 0) {
        return applied;
      }
    }
    return run_subcommand(argv[sub_index], argc - sub_index, argv + sub_index);
  }

  // 例如 `pith --model x mcp list`：子命令在全局选项之后时不要把它当成
  // prompt，而是给出明确错误。`-p/--print` 等显式 print 场景不参与检查。
  if (const std::string prefix_error = pi::cli::check_subcommand_prefix(argc, argv);
      !prefix_error.empty()) {
    std::fprintf(stderr, "pith: %s\n", prefix_error.c_str());
    return 2;
  }

  const auto parsed = pi::cli::parse_args(argc, argv);
  if (!parsed.error.empty()) {
    std::fprintf(stderr, "pith: %s\n", parsed.error.c_str());
    return 2;
  }
  return pi::cli::run_cli(parsed.options);
}

#if !defined(_WIN32)
int main(int argc, char** argv) { return pith_main(argc, argv); }
#else
// Windows 的 argv 来自 ANSI 代码页，中文参数会损坏；改从宽字符命令行
// 重新解析，统一转 UTF-8 后交给现有参数解析。只定义 wmain，避免链接器
// 在 main/wmain 之间选中 mainCRTStartup（LNK4067）。
int wmain(int /*argc*/, wchar_t** /*argv*/) {
  ::SetConsoleOutputCP(CP_UTF8);
  int count = 0;
  LPWSTR* raw = ::CommandLineToArgvW(::GetCommandLineW(), &count);
  if (raw == nullptr) {
    return pith_main(0, nullptr);
  }
  std::vector<std::string> storage;
  storage.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    storage.push_back(pi::platform::detail::from_wide(raw[i]));
  }
  ::LocalFree(raw);
  std::vector<char*> utf8;
  utf8.reserve(storage.size() + 1);
  for (auto& arg : storage) {
    utf8.push_back(arg.data());
  }
  utf8.push_back(nullptr);
  return pith_main(count, utf8.data());
}
#endif
