#include "tui/run.hpp"

#include "cli/runtime.hpp"
#include "tui/app.hpp"
#include "tui/terminal.hpp"

#include <cstdio>

namespace pi::tui {

int run(const cli::Options& options) {
  if (!stdin_is_tty() || !stdout_is_tty()) {
    std::fprintf(stderr, "pi: TUI 需要交互式终端（stdin/stdout 都是 TTY）\n");
    return 2;
  }

  int exit_code = 0;
  auto runtime = cli::build_runtime(options, exit_code);
  if (!runtime) {
    return exit_code;
  }

  pi::agent::AgentLoop loop(*runtime->provider, *runtime->session, *runtime->tools,
                            runtime->agent_options);

  App app(loop, *runtime->session, *runtime, runtime->resources, runtime->model.id, runtime->cwd);
  return app.run();
}

} // namespace pi::tui
