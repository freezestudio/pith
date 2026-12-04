#include "cli/run.hpp"
#include "base/fs.hpp"
#include "base/json.hpp"

#include "base/version.hpp"

#include "agent/event_json.hpp"
#include "agent/loop.hpp"
#include "config/file_args.hpp"
#include "config/paths.hpp"
#include "runtime/runtime.hpp"
#include "context/prompt.hpp"
#include "context/resources.hpp"
#include "provider/models.hpp"
#include "provider/provider.hpp"
#include "platform/terminal.hpp"
#include "rpc/run.hpp"
#include "session/export_html.hpp"
#include "session/store.hpp"
#include "frontend/tui/run.hpp"

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>

namespace pi::cli {

using namespace pi::config;

namespace {

std::atomic<pi::agent::AgentLoop*> g_active_loop{nullptr};

void on_sigint(int) {
  if (auto* loop = g_active_loop.load(std::memory_order_relaxed); loop != nullptr) {
    loop->abort();
  }
}

std::string read_stdin() {
  std::string out;
  char buffer[4096];
  std::size_t n = 0;
  while ((n = std::fread(buffer, 1, sizeof(buffer), stdin)) > 0) {
    out.append(buffer, n);
  }
  return out;
}

std::string assistant_text_of(const pi::agent::Json& message) {
  std::string text;
  const auto it = message.find("content");
  if (it == message.end() || !it->is_array()) {
    return text;
  }
  for (const auto& block : *it) {
    if (block.value("type", "") == "text") {
      text += block.value("text", "");
    }
  }
  return text;
}

void print_models(const std::filesystem::path& agent_dir, const std::filesystem::path& project_dir,
                  const std::string& search) {
  std::vector<std::string> warnings;
  const pi::provider::ModelRegistry registry =
      pi::provider::ModelRegistry::load(agent_dir, project_dir, warnings);
  for (const auto& warning : warnings) {
    std::cerr << "pith: " << warning << '\n';
  }

  const std::vector<const pi::provider::ModelInfo*> models = registry.search(search);
  // 目录里有 qwen-token-plan-individual-cn 这类长 provider 与长模型 ID，
  // 列宽按实际内容计算，避免相邻列粘连。
  std::size_t provider_width = std::string_view{"provider"}.size();
  std::size_t model_width = std::string_view{"model"}.size();
  for (const auto* model : models) {
    provider_width = std::max(provider_width, model->provider.size());
    model_width = std::max(model_width, model->id.size());
  }
  provider_width += 2;
  // 个别 gateway 模型 ID 很长（>60），限制列宽避免整张表被拉散；
  // 超长 ID 仍然完整输出，只是后续列向右移。
  model_width = std::min<std::size_t>(model_width, 46) + 2;
  const auto pad = [](std::string_view text, std::size_t width) {
    std::cout << text;
    const std::size_t gap = text.size() < width ? width - text.size() : 2;
    std::cout << std::string(gap, ' ');
  };

  std::cout << std::left;
  pad("provider", provider_width);
  pad("model", model_width);
  std::cout << std::right << std::setw(8) << "context" << std::setw(9) << "max-out" << "  "
            << std::left << std::setw(9) << "thinking" << "images" << '\n';
  for (const auto* model : models) {
    std::cout << std::left;
    pad(model->provider, provider_width);
    pad(model->id, model_width);
    std::cout << std::right << std::setw(8)
              << pi::provider::format_token_count(model->context_window) << std::setw(9)
              << pi::provider::format_token_count(model->max_tokens) << "  " << std::left
              << std::setw(9) << (model->reasoning ? "yes" : "no")
              << (model->image_input ? "yes" : "no") << '\n';
  }
}

} // namespace

int run_cli(const Options& options) {
  if (options.help) {
    std::cout << help_text();
    return 0;
  }
  if (options.version) {
    std::cout << "pith " << PITH_VERSION << "\n";
    return 0;
  }
  if (options.selftest) {
    return run_selftest();
  }
  if (options.resume && (options.mode != "print" || options.print_forced ||
                         !platform::stdin_is_tty() || !platform::stdout_is_tty())) {
    std::fprintf(stderr, "pith: --resume 需要交互式终端，且不能与 -p/--mode 同用\n");
    return 2;
  }
  if (options.export_html) {
    const std::filesystem::path export_cwd = options.cwd.empty()
                                                 ? std::filesystem::current_path()
                                                 : std::filesystem::absolute(options.cwd);
    const std::filesystem::path export_agent_dir =
        options.agent_dir_set && !options.agent_dir.empty()
            ? std::filesystem::absolute(options.agent_dir)
            : (options.compat_pi ? pi::config::pi_agent_dir() : pi::config::default_agent_dir());
    const std::filesystem::path export_dir =
        options.session_dir.empty() ? export_agent_dir / "sessions" : options.session_dir;
    const auto direct = options.export_input.is_absolute() ? options.export_input
                                                           : export_cwd / options.export_input;
    std::filesystem::path source;
    if (std::filesystem::is_regular_file(direct)) {
      source = direct;
    } else {
      const auto resolved =
          resolve_session_reference(export_dir, export_cwd, pi::fs::to_utf8(options.export_input));
      if (!resolved) {
        std::fprintf(stderr, "pith: %s\n", resolved.error().message.c_str());
        return 1;
      }
      source = *resolved;
    }
    try {
      const auto session = pi::session::Session::load(source);
      std::filesystem::path output;
      if (!options.prompt.empty()) {
        output = pi::fs::from_utf8(options.prompt);
        if (output.is_relative()) {
          output = export_cwd / output;
        }
      }
      const auto written = pi::session::export_html(session, output);
      std::cout << pi::fs::to_utf8(written) << '\n';
      return 0;
    } catch (const std::exception& e) {
      std::fprintf(stderr, "pith: 导出失败: %s\n", e.what());
      return 1;
    }
  }
  if (options.mode == "rpc") {
    if (!options.file_args.empty()) {
      std::fprintf(stderr, "pith: RPC 模式不支持 @file 参数\n");
      return 2;
    }
    return rpc::run(options);
  }
  if (options.mode == "tui") {
    return tui::run(options);
  }
  // 终端下默认进入交互界面（与原生 pi 一致）；-p 强制一次性输出。
  if (options.mode == "print" && !options.print_forced && !options.list_sessions &&
      !options.list_models && platform::stdin_is_tty() && platform::stdout_is_tty()) {
    return tui::run(options);
  }

  const std::filesystem::path cwd = options.cwd.empty() ? std::filesystem::current_path()
                                                        : std::filesystem::absolute(options.cwd);

  const std::filesystem::path agent_dir =
      options.agent_dir_set && !options.agent_dir.empty()
          ? std::filesystem::absolute(options.agent_dir)
          : (options.compat_pi ? pi::config::pi_agent_dir() : pi::config::default_agent_dir());
  const std::filesystem::path project_dir = cwd / (options.compat_pi ? ".pi" : ".pith");
  const std::filesystem::path session_dir =
      options.session_dir.empty() ? agent_dir / "sessions" : options.session_dir;

  if (options.list_models) {
    print_models(agent_dir, project_dir, options.list_models_search);
    return 0;
  }

  if (options.list_sessions) {
    for (const auto& path : list_sessions(session_dir, cwd)) {
      std::cout << pi::fs::to_utf8(path.filename()) << '\n';
    }
    return 0;
  }

  std::string file_text;
  std::vector<base::ImageAttachment> file_images;
  if (!options.file_args.empty()) {
    auto expanded = expand_file_args(options.file_args, cwd);
    if (!expanded) {
      std::cerr << "pith: " << expanded.error().message << '\n';
      return 2;
    }
    file_text = std::move(expanded->text);
    file_images = std::move(expanded->images);
  }

  std::string stdin_text;
  if (!platform::stdin_is_tty()) {
    stdin_text = read_stdin();
  }
  std::string prompt = stdin_text + file_text + options.prompt;
  if (prompt.empty() && file_images.empty()) {
    std::cerr << "pith: 缺少 prompt\n\n" << help_text();
    return 2;
  }
  if (prompt.empty() && !file_images.empty()) {
    prompt = "请查看图片";
  }

  int exit_code = 0;
  auto runtime = pi::runtime::build_runtime(options, exit_code);
  if (!runtime) {
    return exit_code;
  }

  auto expanded = pi::context::expand_input(prompt, runtime->resources);
  if (!expanded) {
    std::fprintf(stderr, "pith: %s\n", expanded.error().message.c_str());
    return 2;
  }
  if (*expanded) {
    prompt = std::move(**expanded);
  }

  pi::agent::AgentLoop loop(*runtime->provider, *runtime->session, *runtime->tools,
                            runtime->agent_options);
  loop.set_steering_mode(agent::queue_mode_from_string(runtime->settings.steering_mode));
  loop.set_follow_up_mode(agent::queue_mode_from_string(runtime->settings.follow_up_mode));
  if (runtime->settings.compaction_enabled_set) {
    loop.options().compaction.enabled = runtime->settings.compaction_enabled;
  }

  g_active_loop.store(&loop, std::memory_order_relaxed);
  std::signal(SIGINT, on_sigint);

  std::string final_text;
  const bool json_mode = options.mode == "json";
  if (json_mode) {
    const auto& header = runtime->session->header();
    std::cout << pi::dump_json(agent::session_event_to_json(
                     header.version, header.id, header.timestamp, pi::fs::to_utf8(runtime->cwd)))
              << '\n';
    std::cout.flush();
  }

  const auto on_event = [&](const pi::agent::AgentEvent& event) {
    if (json_mode) {
      std::cout << pi::dump_json(agent_event_to_json(event)) << '\n';
      std::cout.flush();
    }
    if (event.kind == pi::agent::AgentEvent::Kind::MessageEnd &&
        event.message.value("role", "") == "assistant") {
      final_text = assistant_text_of(event.message);
    }
  };

  std::vector<pi::provider::Json> image_blocks;
  for (const auto& image : file_images) {
    image_blocks.push_back(
        pi::provider::Json{{"type", "image"}, {"mimeType", image.mime}, {"data", image.base64}});
  }

  const auto result = loop.run(prompt, on_event, image_blocks);
  if (json_mode) {
    std::cout << pi::dump_json(agent::agent_settled_event_to_json(result.aborted, result.error))
              << '\n';
    std::cout.flush();
  }

  g_active_loop.store(nullptr, std::memory_order_relaxed);
  std::signal(SIGINT, SIG_DFL);

  if (!json_mode) {
    if (final_text.empty()) {
      for (auto it = runtime->session->entries().rbegin(); it != runtime->session->entries().rend();
           ++it) {
        if (it->is_message() && it->message().role() == "assistant") {
          final_text = it->message().text();
          break;
        }
      }
    }
    if (!final_text.empty()) {
      std::cout << final_text << '\n';
      std::cout.flush();
    }
  }

  if (!result.error.empty()) {
    std::cerr << "pith: " << result.error << '\n';
  }
  if (result.aborted) {
    return 130;
  }
  return result.error.empty() ? 0 : 1;
}

} // namespace pi::cli
