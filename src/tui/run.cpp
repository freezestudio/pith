#include "tui/run.hpp"

#include "cli/file_args.hpp"
#include "cli/runtime.hpp"
#include "tui/app.hpp"
#include "tui/terminal.hpp"

#include <cstdio>
#include <string>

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

  std::string initial_prompt;
  if (!options.file_args.empty()) {
    std::string file_error;
    auto expanded = cli::expand_file_args(options.file_args, runtime->cwd, file_error);
    if (!expanded) {
      std::fprintf(stderr, "pi: %s\n", file_error.c_str());
      return 2;
    }
    initial_prompt = std::move(*expanded);
  }
  if (!options.prompt.empty()) {
    initial_prompt += options.prompt;
  }

  App app(loop, *runtime->session, *runtime, runtime->resources, runtime->model.id, runtime->cwd,
          std::move(initial_prompt));
  return app.run();
}

} // namespace pi::tui
