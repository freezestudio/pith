#include "frontend/tui/app.hpp"

#include "tui/app_helpers.hpp"
#include "tui/transcript_model.hpp"

#include "config/paths.hpp"
#include "auth/auth.hpp"
#include "context/compaction.hpp"
#include "context/settings.hpp"
#include "session/export_html.hpp"
#include "tui/clipboard.hpp"
#include "tui/component.hpp"
#include "tui/external_editor.hpp"
#include "tui/terminal_image.hpp"
#include "base/image.hpp"
#include "base/utf8.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pi::tui {

using namespace detail;

void App::submit() {
  bool command_handled = false;
  struct RefreshFooter {
    App& app;
    bool& handled;
    ~RefreshFooter() {
      if (handled && !app.running_) {
        app.ensure_blank_line();
      }
      app.prompt_dirty_.store(true, std::memory_order_relaxed);
      app.wake_main();
    }
  } refresh{*this, command_handled};

  if (editor_.empty() && pending_images_.empty()) {
    return;
  }
  std::string text = editor_.take();
  pickers_.completion = CompletionState{};
  {
    std::lock_guard lock(io_);
    transcript_.scroll_offset() = 0;
  }
  const std::string command = trim_copy(text);
  if (command == "/exit" || command == "/quit") {
    quit_ = true;
    return;
  }

  // 多行输入逐行回显，保持与编辑区一致的结构。
  std::string echoed;
  echoed.reserve(text.size() + 8);
  std::size_t echo_start = 0;
  while (true) {
    const std::size_t newline = text.find('\n', echo_start);
    const std::size_t echo_end = newline == std::string::npos ? text.size() : newline;
    echoed += " ";
    echoed.append(text, echo_start, echo_end - echo_start);
    if (newline == std::string::npos) {
      break;
    }
    echoed.push_back('\n');
    echo_start = newline + 1;
  }
  std::size_t prompt_line = 0;
  if (fullscreen_) {
    std::lock_guard lock(io_);
    prompt_line = transcript_.lines().size();
  }
  emit_line(echoed);
  if (fullscreen_) {
    std::lock_guard lock(io_);
    transcript_.prompt_lines().push_back(prompt_line);
    if (transcript_.prompt_lines().size() > 500) {
      transcript_.prompt_lines().erase(
          transcript_.prompt_lines().begin(),
          transcript_.prompt_lines().begin() +
              static_cast<std::ptrdiff_t>(transcript_.prompt_lines().size() - 500));
    }
  }
  for (const auto& image : pending_images_) {
    emit_line(paint(" [image: " + image.value("mimeType", std::string{"image/png"}) + ", " +
                        std::to_string(image.value("bytes", std::size_t{0})) + " bytes]",
                    c_dim()));
  }
  if (show_images_ && !fullscreen_ && !pending_images_.empty()) {
    const ImageProtocol protocol = detect_image_protocol();
    const std::size_t width =
        std::min<std::size_t>(40, usable_width() > 4 ? usable_width() - 4 : 1);
    for (const auto& image : pending_images_) {
      const std::string mime = image.value("mimeType", std::string{"image/png"});
      const std::string data = image.value("data", std::string{});
      const std::string sequence = inline_image_sequence(protocol, mime, data, width);
      if (!sequence.empty()) {
        emit_line(sequence);
        emit_line("");
      }
    }
  }
  if (show_images_ && fullscreen_ && !pending_images_.empty() &&
      std::getenv("PITH_FULLSCREEN_IMAGES") != nullptr &&
      std::string_view{std::getenv("PITH_FULLSCREEN_IMAGES")} == "1" &&
      std::getenv("TMUX") == nullptr && detect_image_protocol() == ImageProtocol::Kitty) {
    for (const auto& image : pending_images_) {
      if (image.value("mimeType", std::string{"image/png"}) != "image/png") {
        continue;
      }
      const std::string data = image.value("data", std::string{});
      if (data.empty()) {
        continue;
      }
      FullscreenImage block;
      block.height = 10;
      block.base64 = data;
      {
        std::lock_guard lock(io_);
        block.id = transcript_.next_image_id()++;
        block.start_line = transcript_.lines().size();
        for (std::size_t row = 0; row < block.height; ++row) {
          transcript_.lines().emplace_back();
        }
        transcript_.images().push_back(std::move(block));
      }
    }
    render_fullscreen();
  }
  ensure_blank_line();

  if (handle_slash_command(command)) {
    command_handled = true;
    return;
  }

  // 插件命令：/name args → plugin 的 command/execute。
  if (!command.empty() && command.front() == '/' && runtime_.plugins) {
    const std::size_t space = command.find_first_of(" \t");
    const std::string name =
        command.substr(1, space == std::string::npos ? std::string::npos : space - 1);
    const std::string arguments =
        space == std::string::npos ? std::string{} : trim_copy(command.substr(space + 1));
    if (runtime_.plugins->has_command(name)) {
      auto result = runtime_.plugins->execute_command(name, arguments);
      if (!result.error.empty()) {
        emit_line(paint("\u2717 " + result.error, c_error()));
        command_handled = true;
        return;
      }
      if (const auto prompt = result.result.find("prompt");
          prompt != result.result.end() && prompt->is_string() &&
          !prompt->get<std::string>().empty()) {
        text = prompt->get<std::string>();
      } else {
        if (const auto message = result.result.find("message");
            message != result.result.end() && message->is_string()) {
          emit_line(paint(message->get<std::string>(), c_dim()));
        }
        command_handled = true;
        return;
      }
    }
  }

  auto expanded = context::expand_input(text, resources_);
  if (!expanded) {
    emit_line(paint("\u2717 " + expanded.error().message, c_error()));
    editor_.set_text(text, text.size());
    command_handled = true;
    return;
  }
  if (*expanded) {
    text = std::move(**expanded);
  }

  running_ = true;
  steerable_.store(true, std::memory_order_relaxed);
  steering_active_.store(false, std::memory_order_relaxed);
  abort_notified_ = false;
  shell_abort_.store(false, std::memory_order_relaxed);
  loop_.clear_abort();
  if (worker_.joinable()) {
    worker_.join();
  }
  show_working();
  auto images = pending_images_;
  pending_images_.clear();
  worker_ = std::thread([this, text, images = std::move(images)] { run_agent(text, images); });
}

void App::run_shell(std::string command, bool include_context) {
  auto* bash = runtime_.tools != nullptr ? runtime_.tools->find("bash") : nullptr;
  std::string denied_reason;
  if (runtime_.plugins && runtime_.plugins->has_event_subscribers("user_bash")) {
    plugin::SessionEventResult result = runtime_.plugins->intercept_session_event(
        "user_bash", provider::Json{{"command", command}});
    if (!result.allow) {
      denied_reason = result.reason;
    } else if (const auto it = result.payload.find("command");
               it != result.payload.end() && it->is_string()) {
      command = it->get<std::string>();
    }
  }
  if (bash == nullptr) {
    emit_line(paint("\u2717 bash 工具不可用", c_error()));
  } else if (!denied_reason.empty()) {
    emit_line(paint("\u2717 " + denied_reason, c_error()));
  } else {
    agent::ToolContext context;
    context.cwd = cwd_;
    context.abort = &shell_abort_;
    // `!cmd` 与 agent 内 bash 使用同一套 workspace 沙箱配置。
    context.sandbox = loop_.options().sandbox;
    const auto started = std::chrono::steady_clock::now();
    const agent::ToolResult result = bash->execute(agent::Json{{"command", command}}, context);
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    emit_line(" " + format_tool_header("bash", agent::Json{{"command", command}}));
    emit_indented(format_output_preview(result.text), result.is_error ? c_error() : c_dim());
    ensure_newline();
    emit_line(paint(" Took " + format_duration(seconds), c_dim()));
    ensure_blank_line();

    // `!` 进入模型上下文，`!!` 只留在会话历史；两者都写入 bashExecution。
    provider::Json message = provider::Json::object();
    message["role"] = "bashExecution";
    message["command"] = command;
    message["output"] = result.text;
    message["cancelled"] = shell_abort_.load(std::memory_order_relaxed);
    message["truncated"] = result.details.contains("truncation");
    message["timestamp"] = session::epoch_millis_now();
    if (result.details.contains("exitCode")) {
      message["exitCode"] = result.details["exitCode"];
    }
    if (result.details.contains("fullOutputPath")) {
      message["fullOutputPath"] = result.details["fullOutputPath"];
    }
    if (result.details.contains("fullOutputError")) {
      message["fullOutputError"] = result.details["fullOutputError"];
    }
    if (!include_context) {
      message["excludeFromContext"] = true;
    }
    try {
      session_.append_message(std::move(message));
    } catch (const std::exception& e) {
      emit_line(paint("\u2717 无法写入会话: " + std::string{e.what()}, c_error()));
    }
  }

  {
    std::lock_guard lock(io_);
    clear_working_locked();
  }
  steerable_.store(false, std::memory_order_relaxed);
  steering_active_.store(false, std::memory_order_relaxed);
  running_ = false;
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();
}

void App::run_agent(std::string text, std::vector<provider::Json> images) {
  const auto render = [this](const agent::AgentEvent& event) {
    render_event(event);
    request_footer_redraw();
  };

  agent::RunResult result = loop_.run(std::move(text), render, images);
  // 运行末尾仍有排队消息（例如 steering 恰好在收尾/AgentEnd 时到达）：
  // 重新入队并继续跑完，避免用户输入被静默丢弃。
  while (!result.aborted) {
    for (auto& pending : result.pending_steering) {
      loop_.steer(std::move(pending));
    }
    result.pending_steering.clear();
    if (loop_.queued_count() == 0) {
      break;
    }
    result = loop_.continue_run(render);
  }

  {
    std::lock_guard lock(io_);
    clear_working_locked();
  }
  steerable_.store(false, std::memory_order_relaxed);
  steering_active_.store(false, std::memory_order_relaxed);
  running_ = false;
  prompt_dirty_.store(true, std::memory_order_relaxed);
  wake_main();
}

} // namespace pi::tui
