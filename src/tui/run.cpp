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

  cli::Options current = options;
  bool first = true;
  bool open_resume_picker = current.resume;

  for (;;) {
    int exit_code = 0;
    auto runtime = cli::build_runtime(current, exit_code);
    if (!runtime) {
      return exit_code;
    }

    pi::agent::AgentLoop loop(*runtime->provider, *runtime->session, *runtime->tools,
                              runtime->agent_options);

    std::string initial_prompt;
    if (first) {
      if (!current.file_args.empty()) {
        std::string file_error;
        auto expanded = cli::expand_file_args(current.file_args, runtime->cwd, file_error);
        if (!expanded) {
          std::fprintf(stderr, "pi: %s\n", file_error.c_str());
          return 2;
        }
        initial_prompt = std::move(*expanded);
      }
      if (!current.prompt.empty()) {
        initial_prompt += current.prompt;
      }
    }

    App app(loop, *runtime->session, *runtime, runtime->resources, runtime->model.id, runtime->cwd,
            std::move(initial_prompt), open_resume_picker, first);
    const int code = app.run();

    const auto next = app.take_resume_path();
    if (next.empty()) {
      return code;
    }

    // /resume / --resume：重新装配 runtime 与会话，保持终端与 CLI 选项。
    current.session_path = next;
    current.continue_latest = false;
    current.fork_ref.clear();
    current.no_session = false;
    current.resume = false;
    current.prompt.clear();
    current.file_args.clear();
    first = false;
    open_resume_picker = false;
  }
}

} // namespace pi::tui
