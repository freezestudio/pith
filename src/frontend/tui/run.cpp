#include "frontend/tui/run.hpp"
#include "base/fs.hpp"

#include "config/file_args.hpp"
#include "config/paths.hpp"
#include "runtime/runtime.hpp"
#include "frontend/tui/app.hpp"
#include "tui/keybindings.hpp"
#include "tui/terminal.hpp"
#include "tui/theme.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

namespace pi::tui {

namespace {

Theme resolve_theme(const config::Options& options, const runtime::Runtime& runtime) {
  std::string theme_error;
  const std::string name = !options.use_theme.empty()
                               ? options.use_theme
                               : (runtime.settings.theme.empty() ? "dark" : runtime.settings.theme);

  std::vector<std::string> theme_paths = options.theme_paths;
  theme_paths.insert(theme_paths.end(), runtime.theme_paths.begin(), runtime.theme_paths.end());
  for (const auto& raw : theme_paths) {
    std::filesystem::path path{raw};
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec)) {
      auto theme = load_theme_file(path);
      if (theme) {
        return *theme;
      }
      std::fprintf(stderr, "pith: %s\n", theme.error().message.c_str());
      continue;
    }
    if (std::filesystem::is_directory(path, ec)) {
      std::vector<std::filesystem::path> files;
      for (const auto& item : std::filesystem::directory_iterator(
               path, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (item.is_regular_file() && item.path().extension() == ".json") {
          files.push_back(item.path());
        }
      }
      std::sort(files.begin(), files.end());
      if (!options.use_theme.empty()) {
        files.erase(std::remove_if(files.begin(), files.end(),
                                   [&](const std::filesystem::path& file) {
                                     return file.stem() != options.use_theme;
                                   }),
                    files.end());
      }
      if (!files.empty()) {
        auto theme = load_theme_file(files.front());
        if (theme) {
          return *theme;
        }
        std::fprintf(stderr, "pith: %s\n", theme.error().message.c_str());
      }
      continue;
    }
    std::fprintf(stderr, "pith: 主题路径不存在: %s\n", raw.c_str());
  }

  if (options.load_themes) {
    auto theme = find_theme(name, runtime.agent_dir, runtime.project_dir,
                            runtime.project_trusted);
    if (theme) {
      return *theme;
    }
    theme_error = theme.error().message;
    if (runtime.inherit_pi_resources && !runtime.inherit_agent_dir.empty()) {
      auto inherited = find_theme(name, runtime.inherit_agent_dir, runtime.inherit_project_dir,
                                  runtime.project_trusted);
      if (inherited) {
        return *inherited;
      }
      theme_error = inherited.error().message;
    }
    if (name != "dark" && name != "light") {
      std::fprintf(stderr, "pith: %s\n", theme_error.c_str());
    }
  }
  return builtin_theme(name);
}

Keybindings resolve_keybindings(const config::Options& options, const runtime::Runtime& runtime) {
  std::vector<std::string> warnings;
  Keybindings bindings =
      Keybindings::load(runtime.agent_dir, runtime.project_dir, runtime.project_trusted,
                        options.load_keybindings, warnings);
  if (runtime.inherit_pi_resources && !runtime.inherit_agent_dir.empty()) {
    const Keybindings inherited =
        Keybindings::load(runtime.inherit_agent_dir, runtime.inherit_project_dir,
                          runtime.project_trusted, options.load_keybindings, warnings);
    bindings.merge_missing(inherited);
  }
  for (const auto& raw : options.keybinding_paths) {
    std::filesystem::path path{raw};
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec)) {
      if (auto merged = bindings.merge_file(path, warnings); !merged) {
        warnings.push_back(merged.error().message);
      }
    } else {
      warnings.push_back("keybindings 路径不存在: " + raw);
    }
  }
  for (const auto& warning : warnings) {
    std::fprintf(stderr, "pith: %s\n", warning.c_str());
  }
  return bindings;
}

} // namespace

int run(const config::Options& options) {
  if (!stdin_is_tty() || !stdout_is_tty()) {
    std::fprintf(stderr, "pith: TUI 需要交互式终端（stdin/stdout 都是 TTY）\n");
    return 2;
  }

  config::Options current = options;
  const bool cli_model_explicit = options.model_set || options.provider_set;
  const bool cli_thinking_explicit = options.thinking_set;
  bool first = true;
  bool open_resume_picker = current.resume;
  App::SessionAction note_action = App::SessionAction::None;

  for (;;) {
    int exit_code = 0;
    const bool no_session_option = current.no_session;
    auto runtime = pi::runtime::build_runtime(current, exit_code);
    if (!runtime) {
      return exit_code;
    }

    pi::agent::AgentLoop loop(*runtime->provider, *runtime->session, *runtime->tools,
                              runtime->agent_options);
    loop.set_steering_mode(agent::queue_mode_from_string(runtime->settings.steering_mode));
    loop.set_follow_up_mode(agent::queue_mode_from_string(runtime->settings.follow_up_mode));
    if (runtime->settings.compaction_enabled_set) {
      loop.options().compaction.enabled = runtime->settings.compaction_enabled;
    }

    std::string initial_prompt;
    std::vector<provider::Json> initial_images;
    if (first) {
      if (!current.file_args.empty()) {
        auto expanded = config::expand_file_args(current.file_args, runtime->cwd);
        if (!expanded) {
          std::fprintf(stderr, "pith: %s\n", expanded.error().message.c_str());
          return 2;
        }
        initial_prompt = std::move(expanded->text);
        for (const auto& image : expanded->images) {
          initial_images.push_back(provider::Json{{"type", "image"},
                                                  {"mimeType", image.mime},
                                                  {"data", image.base64},
                                                  {"bytes", image.bytes}});
        }
      }
      if (!current.prompt.empty()) {
        initial_prompt += current.prompt;
      }
    }

    std::string note;
    if (note_action == App::SessionAction::New) {
      note = "New session  " + pi::fs::to_utf8(runtime->session_path.filename());
    } else if (note_action == App::SessionAction::Fork) {
      note = "Forked \u2192 " + pi::fs::to_utf8(runtime->session_path.filename());
    } else if (note_action == App::SessionAction::Resume) {
      note = "Resumed  " + pi::fs::to_utf8(runtime->session_path.filename());
    } else if (note_action == App::SessionAction::Reload) {
      note = "Reloaded  " + pi::fs::to_utf8(runtime->session_path.filename());
    } else if (note_action == App::SessionAction::Import) {
      note = "Imported  " + pi::fs::to_utf8(runtime->session_path.filename());
    }

    const std::string tui_mode =
        current.tui_mode_set
            ? current.tui_mode
            : (runtime->settings.tui_mode.empty() ? std::string{"fullscreen"}
                                                  : runtime->settings.tui_mode);
    const bool fullscreen = tui_mode == "fullscreen";

    App app(loop, *runtime->session, *runtime, runtime->resources, runtime->model.id, runtime->cwd,
            std::move(initial_prompt), open_resume_picker, first, std::move(note), fullscreen,
            std::move(initial_images), resolve_theme(current, *runtime),
            resolve_keybindings(current, *runtime));
    const int code = app.run();

    const App::SessionRequest request = app.take_session_request();
    if (request.action == App::SessionAction::None) {
      return code;
    }

    // 保留 TUI 内热切换后的模型 / thinking；恢复其它会话时优先使用会话自身的记录。
    const bool keep_model = request.action != App::SessionAction::Resume || cli_model_explicit;
    const bool keep_thinking =
        request.action != App::SessionAction::Resume || cli_thinking_explicit;
    if (keep_model) {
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
    } else {
      current.provider_set = false;
      current.model_set = false;
      current.api_set = false;
      current.base_url_set = false;
    }
    if (keep_thinking) {
      current.thinking = loop.options().thinking;
      current.thinking_set = true;
      current.thinking_level = loop.options().thinking_level;
      current.effort = loop.options().effort;
    } else {
      current.thinking_set = false;
    }

    if (request.action == App::SessionAction::New) {
      current.session_path.clear();
    } else if (request.action == App::SessionAction::Fork) {
      const auto session_dir =
          current.session_dir.empty() ? runtime->agent_dir / "sessions" : current.session_dir;
      const auto destination = config::new_session_path(session_dir, runtime->cwd);
      try {
        config::fork_session(runtime->session_path, destination, runtime->cwd);
      } catch (const std::exception& e) {
        std::fprintf(stderr, "pith: fork 失败: %s\n", e.what());
        return 1;
      }
      current.session_path = destination;
    } else if (request.action == App::SessionAction::Reload) {
      // 保持当前会话文件，重建 runtime/资源/keybindings/theme。
      if (no_session_option) {
        current.session_path.clear();
      } else {
        current.session_path = runtime->session_path;
      }
    } else {
      current.session_path = request.path;
    }

    current.continue_latest = false;
    current.fork_ref.clear();
    current.no_session = (request.action == App::SessionAction::Reload && no_session_option);
    current.resume = false;
    current.prompt.clear();
    current.file_args.clear();
    first = false;
    open_resume_picker = false;
    note_action = request.action;
  }
}

} // namespace pi::tui
