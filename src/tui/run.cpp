#include "tui/run.hpp"

#include "cli/file_args.hpp"
#include "cli/paths.hpp"
#include "cli/runtime.hpp"
#include "tui/app.hpp"
#include "tui/terminal.hpp"

#include <cstdio>
#include <exception>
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
  App::SessionAction note_action = App::SessionAction::None;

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

    std::string note;
    if (note_action == App::SessionAction::New) {
      note = "New session  " + runtime->session_path.filename().native();
    } else if (note_action == App::SessionAction::Fork) {
      note = "Forked \u2192 " + runtime->session_path.filename().native();
    } else if (note_action == App::SessionAction::Resume) {
      note = "Resumed  " + runtime->session_path.filename().native();
    }

    App app(loop, *runtime->session, *runtime, runtime->resources, runtime->model.id, runtime->cwd,
            std::move(initial_prompt), open_resume_picker, first, std::move(note));
    const int code = app.run();

    const App::SessionRequest request = app.take_session_request();
    if (request.action == App::SessionAction::None) {
      return code;
    }

    // 保留 TUI 内热切换后的模型 / thinking，供新会话继续使用。
    current.provider = runtime->model.provider;
    current.provider_set = true;
    current.model = runtime->model.id;
    current.model_set = true;
    current.api = runtime->api;
    current.api_set = true;
    if (!runtime->model.base_url.empty()) {
      current.base_url = runtime->model.base_url;
      current.base_url_set = true;
    }
    current.thinking = loop.options().thinking;
    current.thinking_level = loop.options().thinking_level;
    current.effort = loop.options().effort;

    if (request.action == App::SessionAction::New) {
      current.session_path.clear();
    } else if (request.action == App::SessionAction::Fork) {
      const auto session_dir =
          current.session_dir.empty() ? cli::default_session_dir() : current.session_dir;
      const auto destination = cli::new_session_path(session_dir, runtime->cwd);
      try {
        cli::fork_session(runtime->session_path, destination, runtime->cwd);
      } catch (const std::exception& e) {
        std::fprintf(stderr, "pi: fork 失败: %s\n", e.what());
        return 1;
      }
      current.session_path = destination;
    } else {
      current.session_path = request.path;
    }

    current.continue_latest = false;
    current.fork_ref.clear();
    current.no_session = false;
    current.resume = false;
    current.prompt.clear();
    current.file_args.clear();
    first = false;
    open_resume_picker = false;
    note_action = request.action;
  }
}

} // namespace pi::tui
