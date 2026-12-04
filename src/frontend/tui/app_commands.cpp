#include "frontend/tui/app.hpp"
#include "base/fs.hpp"
#include "platform/child_process.hpp"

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
#include "base/version.hpp"


#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pi::tui {

using namespace detail;

bool App::handle_slash_command(const std::string& command) {
  if (command == "/image" || command.rfind("/image ", 0) == 0) {
    if (command.size() <= 6) {
      emit_line(
          paint("已附加 " + std::to_string(pending_images_.size()) + " 张图片；用法 /image <path>",
                c_dim()));
    } else if (!runtime_.model.image_input) {
      emit_line(paint("\u2717 当前模型不支持图片输入", c_error()));
    } else if (pending_images_.size() >= 8) {
      emit_line(paint("\u2717 一次最多附加 8 张图片", c_error()));
    } else {
      std::filesystem::path path = trim_copy(command.substr(7));
      if (path.is_relative()) {
        path = cwd_ / path;
      }
      const auto image = base::read_image_file(path);
      if (!image) {
        emit_line(paint("\u2717 " + image.error().message, c_error()));
      } else {
        pending_images_.push_back(agent::Json{{"type", "image"},
                                              {"mimeType", image->mime},
                                              {"data", image->base64},
                                              {"bytes", image->bytes}});
        emit_line(paint("\u2713 image attached: " + image->mime + ", " +
                            std::to_string(image->bytes) + " bytes",
                        c_success()));
      }
    }
    return true;
  }

  if (command == "/session") {
    const std::int64_t tokens = loop_.estimated_context_tokens();
    const std::int64_t window = loop_.options().compaction.context_window;
    const int percent = window > 0 ? static_cast<int>(tokens * 100 / window) : 0;
    emit_line(paint(
        "messages=" + std::to_string(session_.message_count()) + "  \u00b7  context\u2248" +
            std::to_string(tokens) + "/" + std::to_string(window) + " (" + std::to_string(percent) +
            "%)  \u00b7  auto-compact=" + (loop_.options().compaction.enabled ? "on" : "off"),
        c_dim()));
    return true;
  }

  if (command == "/search" || command.rfind("/search ", 0) == 0) {
    if (!fullscreen_) {
      emit_line(paint("\u2717 transcript 搜索仅支持 fullscreen 模式", c_error()));
    } else {
      open_search(command.size() > 8 ? trim_copy(command.substr(8)) : "");
    }
    return true;
  }

  if (command == "/export" || command.rfind("/export ", 0) == 0) {
    std::string raw = command.size() > 7 ? trim_copy(command.substr(7)) : std::string{};
    if (!raw.empty() && (raw.front() == '"' || raw.front() == '\'')) {
      const char quote = raw.front();
      raw.erase(0, 1);
      const std::size_t close = raw.find(quote);
      if (close != std::string::npos) {
        raw.resize(close);
      }
    }
    if (raw == "~" || raw.rfind("~/", 0) == 0) {
      if (const char* home = std::getenv("HOME"); home != nullptr) {
        raw = std::string{home} + raw.substr(1);
      }
    }

    std::filesystem::path output;
    if (raw.empty()) {
      output = cwd_ / ("pith-session-" + pi::fs::to_utf8(runtime_.session_path.stem()) + ".html");
    } else {
      output = raw;
      if (output.is_relative()) {
        output = cwd_ / output;
      }
    }

    try {
      if (output.extension() == ".jsonl") {
        std::error_code ec;
        std::filesystem::create_directories(output.parent_path(), ec);
        std::filesystem::copy_file(runtime_.session_path, output,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
          emit_line(paint("\u2717 导出失败: " + ec.message(), c_error()));
        } else {
          emit_line(paint("\u2713 Session exported to: " + pi::fs::to_utf8(output), c_success()));
        }
      } else {
        const auto path = session::export_html(session_, output);
        emit_line(paint("\u2713 Session exported to: " + pi::fs::to_utf8(path), c_success()));
      }
    } catch (const std::exception& e) {
      emit_line(paint("\u2717 导出失败: " + std::string{e.what()}, c_error()));
    }
    return true;
  }

  if (command == "/hotkeys") {
    emit_line(paint("Enter 提交  \u00b7  Ctrl-J/Shift-Enter 换行  \u00b7  Ctrl-D 退出",
                    c_dim()));
    emit_line(paint("\u2191/\u2193 多行移动/历史  \u00b7  \u2190/\u2192 移动  \u00b7  Ctrl-A/E 行首/行尾",
                    c_dim()));
    emit_line(paint("Alt-\u2190/\u2192 或 Alt-B/F 按词  \u00b7  Ctrl-K/U 删到行尾/行首", c_dim()));
    emit_line(paint("Ctrl-W/Alt-Backspace 删词  \u00b7  Ctrl-O 工具输出  \u00b7  Ctrl-T thinking 显隐",
                    c_dim()));
    emit_line(paint("Esc 中止  \u00b7  Ctrl-C 清空/双击退出  \u00b7  Ctrl-Z 挂起", c_dim()));
    emit_line(paint("Ctrl-P/Ctrl-Shift-P 切换模型  \u00b7  Ctrl-L 模型选择  \u00b7  Shift-Tab thinking",
                    c_dim()));
    emit_line(paint("运行中 Enter steering  \u00b7  Alt-Enter follow-up  \u00b7  Alt-Up 取回队列",
                    c_dim()));
    emit_line(paint("/ 命令  \u00b7  @ 文件补全  \u00b7  ! bash", c_dim()));
    emit_line(paint("Ctrl-F（空输入）或 /search 搜索 fullscreen transcript", c_dim()));
    if (fullscreen_) {
      emit_line(paint(
          "fullscreen：PgUp/PgDn 或滚轮翻阅  \u00b7  点击选择器条目  \u00b7  点击内容回到最新",
          c_dim()));
    }
    emit_line(paint("当前绑定：", c_accent()));
    static const std::unordered_map<std::string, std::string> labels = {
        {"app.clear", "清空输入"},
        {"app.clipboard.pasteImage", "粘贴图片"},
        {"app.editor.external", "外部编辑器"},
        {"app.exit", "退出"},
        {"app.interrupt", "中止"},
        {"app.message.copy", "复制回复"},
        {"app.message.dequeue", "取回队列"},
        {"app.message.followUp", "follow-up"},
        {"app.model.cycleBackward", "上一个模型"},
        {"app.model.cycleForward", "下一个模型"},
        {"app.model.select", "选择模型"},
        {"app.search", "搜索"},
        {"app.suspend", "挂起"},
        {"app.thinking.cycle", "thinking 循环"},
        {"app.thinking.toggle", "thinking 显隐"},
        {"app.tools.expand", "工具展开"},
        {"tui.input.newLine", "换行"},
        {"tui.input.submit", "提交"},
        {"tui.editor.undo", "撤销"},
        {"tui.editor.yank", "粘贴 kill ring"},
        {"tui.editor.yankPop", "yank-pop"},
        {"tui.editor.cursorWordLeft", "按词左移"},
        {"tui.editor.cursorWordRight", "按词右移"},
        {"tui.editor.deleteWordForward", "删除下一个词"},
    };
    for (const auto& [action, keys] : keybindings_.entries()) {
      std::string joined;
      for (std::size_t i = 0; i < keys.size(); ++i) {
        if (i > 0) {
          joined += " / ";
        }
        joined += keys[i];
      }
      const auto label = labels.find(action);
      const std::string name = label == labels.end() ? action : label->second;
      emit_line(paint("  " + name + "  " + joined, c_dim()));
    }
    emit_line(paint("自定义键位：<agent-dir>/keybindings.json 或 --keybindings <path>", c_dim()));
    return true;
  }

  if (command == "/copy") {
    copy_last_message();
    return true;
  }

  if (command == "/changelog") {
    emit_line(paint("pith " PITH_VERSION, c_accent()));
    emit_line(paint("  \u00b7 TUI: 多行编辑、bracketed paste、CSI-u/modifyOtherKeys", c_dim()));
    emit_line(paint("  \u00b7 队列: steering/follow-up/dequeue、逐条消费", c_dim()));
    emit_line(paint("  \u00b7 输出: 全局工具折叠、thinking 隐藏、滚动条、工具块点击", c_dim()));
    emit_line(paint("  \u00b7 会话: resume/tree/fork/import、树过滤/折叠/标签", c_dim()));
    emit_line(paint("  \u00b7 资源: skills/prompts/MCP、settings、scoped models、reload", c_dim()));
    emit_line(paint("  \u00b7 输入: Ctrl-V 剪贴板/拖放图片、鼠标拖选复制", c_dim()));
    return true;
  }

  if (command == "/bug" || command.rfind("/bug ", 0) == 0) {
    const std::string description =
        command.size() > 4 ? trim_copy(command.substr(4)) : std::string{};
    const auto path = cwd_ / ("pith-bug-" + local_timestamp() + ".md");
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
      emit_line(paint("\u2717 无法写入 " + pi::fs::to_utf8(path), c_error()));
      return true;
    }
    out << "# pith bug report\n\n";
    out << "- version: " PITH_VERSION "\n";
    out << "- generated: " << local_timestamp() << "\n";
    out << "- cwd: " << pi::fs::to_utf8(cwd_) << "\n";
    out << "- provider: " << runtime_.model.provider << "\n";
    out << "- model: " << model_ << "\n";
    out << "- thinking: " << (loop_.options().thinking ? loop_.options().thinking_level : "off")
        << "\n";
    out << "- session: " << pi::fs::to_utf8(runtime_.session_path) << "\n";
    out << "- session-id: " << session_.header().id << "\n";
    out << "- messages: " << session_.message_count() << "\n";
    out << "- tools: ";
    if (runtime_.tools != nullptr) {
      bool first = true;
      for (const auto& spec : runtime_.tools->specs()) {
        if (!first) {
          out << ", ";
        }
        out << spec.name;
        first = false;
      }
    }
    out << "\n\n## description\n\n" << description << "\n";
    out.flush();
    if (!out) {
      emit_line(paint("\u2717 写入失败: " + pi::fs::to_utf8(path), c_error()));
    } else {
      emit_line(paint("\u2713 已生成 " + pi::fs::to_utf8(path), c_success()));
    }
    ensure_blank_line();
    return true;
  }

  if (command == "/share") {
    const auto path = std::filesystem::temp_directory_path() /
                      ("pith-share-" + session_.header().id + ".html");
    try {
      (void)session::export_html(session_, path);
    } catch (const std::exception& e) {
      emit_line(paint("\u2717 导出失败: " + std::string{e.what()}, c_error()));
      return true;
    }
    pi::platform::SpawnOptions options;
    options.program = "gh";
    options.args = {"gist", "create", "--desc", "pith session", pi::fs::to_utf8(path)};
    auto gh = pi::platform::ChildProcess::spawn(options);
    if (gh) {
      std::string url;
      char buffer[512];
      while (true) {
        const auto n = (*gh)->read_some(buffer, sizeof(buffer), 5000);
        if (!n.has_value() || *n == 0) {
          break;
        }
        url.append(buffer, *n);
      }
      const int status = (*gh)->wait();
      while (!url.empty() && (url.back() == 10 || url.back() == 13)) {
        url.pop_back();
      }
      if (status == 0 && !url.empty()) {
        emit_line(paint("✓ " + url, c_success()));
        ensure_blank_line();
        return true;
      }
    }
    emit_line(paint("\u00b7 未上传（缺少 gh 或上传失败）；本地 HTML: " + pi::fs::to_utf8(path), c_warning()));
    ensure_blank_line();
    return true;
  }

  if (command == "/import" || command.rfind("/import ", 0) == 0) {
    std::string raw = command.size() > 7 ? trim_copy(command.substr(7)) : std::string{};
    if (!raw.empty() && (raw.front() == '"' || raw.front() == '\'')) {
      const char quote = raw.front();
      raw.erase(0, 1);
      const std::size_t close = raw.find(quote);
      if (close != std::string::npos) {
        raw.resize(close);
      }
    }
    if (raw.empty()) {
      emit_line(paint("\u2717 用法: /import <session.jsonl>", c_error()));
      return true;
    }
    std::filesystem::path source{raw};
    if (source.is_relative()) {
      source = cwd_ / source;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(source, ec)) {
      emit_line(paint("\u2717 文件不存在: " + pi::fs::to_utf8(source), c_error()));
      return true;
    }
    try {
      (void)session::Session::load(source);
    } catch (const std::exception& e) {
      emit_line(paint("\u2717 不是有效会话: " + std::string{e.what()}, c_error()));
      return true;
    }
    std::filesystem::path dir = runtime_.session_path.parent_path();
    if (dir.empty()) {
      dir = runtime_.agent_dir / "sessions";
    }
    std::filesystem::path destination = dir / source.filename();
    if (destination != source && std::filesystem::exists(destination, ec)) {
      destination = dir / (pi::fs::to_utf8(source.stem()) + "-imported-" +
                           session::generate_session_id() + ".jsonl");
    }
    if (destination != source) {
      std::filesystem::create_directories(dir, ec);
      std::filesystem::copy_file(source, destination,
                                 std::filesystem::copy_options::overwrite_existing, ec);
      if (ec) {
        emit_line(paint("\u2717 导入失败: " + ec.message(), c_error()));
        return true;
      }
    }
    session_action_ = SessionAction::Import;
    resume_path_ = destination;
    quit_ = true;
    return true;
  }

  if (command == "/plugins") {
    show_plugins();
    return true;
  }

  if (command == "/login" || command.rfind("/login ", 0) == 0) {
    const std::string provider = command.size() > 6 ? trim_copy(command.substr(6)) : std::string{};
    if (provider.empty()) {
      open_login();
    } else {
      pickers_.login.providers = {provider};
      pickers_.login.selected = 0;
      pickers_.login.active = true;
      begin_login_key();
      draw_footer();
    }
    return true;
  }

  if (command == "/logout" || command.rfind("/logout ", 0) == 0) {
    const std::string provider =
        command.size() > 8 ? trim_copy(command.substr(8)) : runtime_.model.provider;
    logout_provider(provider);
    return true;
  }

  if (command == "/reload") {
    session_action_ = SessionAction::Reload;
    quit_ = true;
    return true;
  }

  if (command == "/scoped-models") {
    open_scoped_models();
    return true;
  }

  if (command == "/settings") {
    open_settings();
    return true;
  }

  if (command == "/tools") {
    emit_line(paint("Tools:", c_accent()));
    if (runtime_.tools == nullptr || runtime_.tools->size() == 0) {
      emit_line(paint("  (none)", c_dim()));
    } else {
      for (const auto& spec : runtime_.tools->all_specs()) {
        const bool active = runtime_.tools->is_active(spec.name);
        emit_line(paint("  " + spec.name + (active ? "" : "  (deferred)"), c_dim()));
      }
    }
    return true;
  }

  if (command == "/trust" || command == "/untrust") {
    const bool trusted = command == "/trust";
    const auto saved = context::save_project_trust(runtime_.agent_dir, runtime_.cwd, trusted);
    if (saved) {
      notify_plugins("project_trust",
                     provider::Json{{"trusted", trusted}, {"cwd", pi::fs::to_utf8(runtime_.cwd)}});
      emit_line(paint(trusted ? "\u2713 project trusted; restart to load project resources"
                              : "\u2713 project untrusted; restart to skip project resources",
                      c_success()));
    } else {
      emit_line(paint("\u2717 " + saved.error().message, c_error()));
    }
    return true;
  }

  if (command == "/name" || command.rfind("/name ", 0) == 0) {
    if (command == "/name") {
      const std::string current = session_.session_name();
      emit_line(paint("session name: " + (current.empty() ? std::string{"(unnamed)"} : current),
                      c_dim()));
    } else {
      const std::string name = trim_copy(command.substr(6));
      session_.append_session_info(name);
      notify_plugins("session_info_changed", provider::Json{{"name", name}});
      emit_line(
          paint(name.empty() ? "\u2713 session name cleared" : "\u2713 session name \u2192 " + name,
                c_success()));
    }
    return true;
  }

  if (command == "/thinking" || command.rfind("/thinking ", 0) == 0) {
    std::string level = trim_copy(command.size() > 10 ? command.substr(10) : "");
    level = lower_copy(level);
    if (level.empty()) {
      emit_line(
          paint("当前 thinking: " +
                    std::string{loop_.options().thinking ? loop_.options().thinking_level : "off"},
                c_dim()));
      emit_line(paint("用法: /thinking <off|minimal|low|medium|high|xhigh|max>", c_dim()));
    } else if (!is_thinking_level(level)) {
      emit_line(paint("\u2717 未知 thinking 级别: " + level, c_error()));
    } else {
      apply_thinking_level(level);
    }
    return true;
  }

  if (command == "/tree") {
    open_tree_picker();
    return true;
  }

  if (command == "/sessions") {
    const auto session_dir = runtime_.options.session_dir.empty() ? runtime_.agent_dir / "sessions"
                                                                  : runtime_.options.session_dir;
    const auto sessions = config::list_sessions(session_dir, runtime_.cwd);
    emit_line(paint("当前目录会话（* = 当前）", c_dim()));
    std::size_t shown = 0;
    for (auto it = sessions.rbegin(); it != sessions.rend() && shown < 20; ++it, ++shown) {
      const bool current = *it == runtime_.session_path;
      emit_line(paint(std::string{current ? "* " : "  "} + pi::fs::to_utf8(it->filename()),
                      current ? c_accent() : c_dim()));
    }
    emit_line(paint("使用 --session <id> 或 /resume 打开会话", c_dim()));
    return true;
  }

  if (command == "/resume") {
    open_session_picker();
    return true;
  }

  if (command == "/new") {
    auto allowed = intercept_plugin_event("session_before_new", provider::Json::object());
    if (!allowed) {
      return true;
    }
    notify_plugins("session_before_new", *allowed);
    session_action_ = SessionAction::New;
    quit_ = true;
    return true;
  }

  if (command == "/fork" || command == "/clone") {
    auto allowed =
        intercept_plugin_event("session_before_fork", provider::Json{{"command", command}});
    if (!allowed) {
      return true;
    }
    notify_plugins("session_before_fork", *allowed);
    session_action_ = SessionAction::Fork;
    quit_ = true;
    return true;
  }

  if (command == "/model" || command.rfind("/model ", 0) == 0) {
    if (command.size() <= 6) {
      open_model_picker();
      return true;
    }
    std::string pattern = trim_copy(command.substr(7));
    auto switched = runtime_.switch_model(pattern, "", loop_.options());
    if (switched) {
      loop_.cancel_cache_warming();
      model_ = switched->id;
      emit_line(paint("\u2713 model \u2192 " + switched->provider + "/" + switched->id,
                      c_success()));
    } else {
      emit_line(paint("\u2717 " + switched.error().message, c_error()));
    }
    return true;
  }

  if (command == "/compact" || command.rfind("/compact ", 0) == 0) {
    std::string instructions;
    if (command.size() > 9) {
      instructions = trim_copy(command.substr(9));
    }
    auto allowed = intercept_plugin_event(
        "session_before_compact", provider::Json{{"instructions", instructions}});
    if (!allowed) {
      return true;
    }
    instructions = allowed->value("instructions", instructions);
    notify_plugins("session_before_compact", *allowed);
    loop_.compact(instructions, [this](const agent::AgentEvent& event) { render_event(event); });
    return true;
  }

  if (!command.empty() && command.front() == '!') {
    bool include_context = true;
    std::size_t prefix = 1;
    if (command.starts_with("!!")) {
      include_context = false;
      prefix = 2;
    }
    std::string shell_command = trim_copy(command.substr(prefix));
    if (shell_command.empty()) {
      emit_line(paint("\u2717 用法: !<bash command> 或 !!<bash command>", c_error()));
      return true;
    }
    running_ = true;
    steerable_.store(false, std::memory_order_relaxed);
    steering_active_.store(false, std::memory_order_relaxed);
    abort_notified_ = false;
    shell_abort_.store(false, std::memory_order_relaxed);
    if (worker_.joinable()) {
      worker_.join();
    }
    show_working();
    worker_ = std::thread(
        [this, shell_command, include_context] { run_shell(shell_command, include_context); });
    return true;
  }

  return false;
}

} // namespace pi::tui
