#include "cli/args.hpp"
#include "cli/doctor_cli.hpp"
#include "auth/auth.hpp"
#include "cli/mcp_cli.hpp"
#include "cli/migrate.hpp"
#include "cli/plugin_cli.hpp"
#include "cli/run.hpp"
#include "cli/sign_cli.hpp"

#include <csignal>
#include <cstdio>
#include <string_view>

int main(int argc, char** argv) {
  // 写插件/子进程管道时避免 SIGPIPE 直接终止进程；按 EPIPE 处理。
  std::signal(SIGPIPE, SIG_IGN);
  if (argc > 1 && std::string_view{argv[1]} == "auth") {
    return pi::auth::run_auth_command(argc - 1, argv + 1);
  }
  if (argc > 1 && std::string_view{argv[1]} == "mcp") {
    return pi::cli::run_mcp_command(argc - 1, argv + 1);
  }
  if (argc > 1 && std::string_view{argv[1]} == "migrate") {
    return pi::cli::run_migrate_command(argc - 1, argv + 1);
  }
  if (argc > 1 && std::string_view{argv[1]} == "plugin") {
    return pi::cli::run_plugin_command(argc - 1, argv + 1);
  }
  if (argc > 1 && std::string_view{argv[1]} == "doctor") {
    return pi::cli::run_doctor_command(argc - 1, argv + 1);
  }
  if (argc > 1 && (std::string_view{argv[1]} == "sign" ||
                   std::string_view{argv[1]} == "verify")) {
    return pi::cli::run_sign_command(argc - 1, argv + 1);
  }
  const auto parsed = pi::cli::parse_args(argc, argv);
  if (!parsed.error.empty()) {
    std::fprintf(stderr, "pith: %s\n", parsed.error.c_str());
    return 2;
  }
  return pi::cli::run_cli(parsed.options);
}
