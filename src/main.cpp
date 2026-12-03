#include "cli/args.hpp"
#include "cli/doctor_cli.hpp"
#include "auth/auth.hpp"
#include "cli/mcp_cli.hpp"
#include "cli/migrate.hpp"
#include "cli/plugin_cli.hpp"
#include "cli/run.hpp"
#include "cli/sign_cli.hpp"
#include "platform/process.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

namespace {

bool is_subcommand(std::string_view command) {
  return command == "auth" || command == "mcp" || command == "migrate" ||
         command == "plugin" || command == "doctor" || command == "sign" ||
         command == "verify";
}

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
      const auto absolute = std::filesystem::absolute(value, ec);
      const std::string resolved = ec ? value : absolute.native();
      pi::platform::set_env("PITH_AGENT_DIR", resolved);
    } else {
      std::error_code ec;
      std::filesystem::current_path(value, ec);
      if (ec) {
        std::fprintf(stderr, "pith: 无法切换目录 %s: %s\n", value.c_str(), ec.message().c_str());
        return 2;
      }
    }
  }
  return 0;
}

} // namespace

int main(int argc, char** argv) {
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

  const auto parsed = pi::cli::parse_args(argc, argv);
  if (!parsed.error.empty()) {
    std::fprintf(stderr, "pith: %s\n", parsed.error.c_str());
    return 2;
  }
  return pi::cli::run_cli(parsed.options);
}
