#include "plugin/host.hpp"
#include "base/json.hpp"

#include "base/child_process.hpp"
#include "plugin/signature.hpp"

#include "plugin/native.hpp"

#include "tool_api/sandbox.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace pi::plugin {

namespace {

constexpr int kWriteTimeoutMs = 5000;
constexpr std::size_t kMaxInputLineBytes = 16 * 1024 * 1024;

std::int64_t elapsed_us(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

std::vector<std::string> changed_fields(const Json& before, const Json& after) {
  std::vector<std::string> fields;
  if (!before.is_object() || !after.is_object()) {
    return fields;
  }
  for (auto it = before.begin(); it != before.end(); ++it) {
    const auto other = after.find(it.key());
    if (other == after.end() || *other != it.value()) {
      fields.push_back(it.key());
    }
  }
  for (auto it = after.begin(); it != after.end(); ++it) {
    if (!before.contains(it.key())) {
      fields.push_back(it.key());
    }
  }
  return fields;
}

Result<Json> parse_response(const std::string& line) {
  Json message;
  try {
    message = Json::parse(line);
  } catch (const std::exception& e) {
    return fail(std::string{"插件响应不是合法 JSON: "} + e.what());
  }
  if (!message.is_object()) {
    return fail("插件响应必须是对象");
  }
  if (const auto error = message.find("error"); error != message.end()) {
    if (error->is_string()) {
      return fail(error->get<std::string>());
    }
    if (error->is_object()) {
      return fail(error->value("message", "插件调用失败"));
    }
    return fail("插件返回错误");
  }
  if (const auto result = message.find("result"); result != message.end()) {
    return *result;
  }
  return Json::object();
}

class PluginTool final : public agent::Tool {
public:
  PluginTool(std::shared_ptr<PluginProcess> process, PluginToolSpec spec)
      : process_(std::move(process)), spec_(std::move(spec)) {}

  [[nodiscard]] std::string_view name() const noexcept override { return spec_.name; }
  [[nodiscard]] std::string_view description() const noexcept override {
    return spec_.description;
  }
  [[nodiscard]] agent::Json parameters() const override { return spec_.parameters; }

  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override {
    (void)context;
    auto response = process_->request(
        "tool/execute", agent::Json{{"name", spec_.name}, {"arguments", arguments}}, 0,
        context.abort);
    if (!response) {
      return agent::ToolResult{response.error().message, true, agent::Json::object()};
    }
    const std::string output = response->value("output", "");
    const bool is_error = response->value("isError", false);
    agent::Json details = agent::Json::object();
    if (const auto it = response->find("details"); it != response->end() && it->is_object()) {
      details = *it;
    }
    return agent::ToolResult{output, is_error, std::move(details)};
  }

private:
  std::shared_ptr<PluginProcess> process_;
  PluginToolSpec spec_;
};

} // namespace

PluginProcess::~PluginProcess() { stop(); }

Result<std::shared_ptr<PluginProcess>> PluginProcess::start(const PluginManifest& manifest,
                                                            std::vector<std::string>& warnings) {
  if (manifest.command.empty()) {
    return fail("插件 " + manifest.name + " 缺少 command");
  }
  tool::SandboxConfig sandbox;
  std::filesystem::path sandbox_temp;
  if (manifest.sandbox == "workspace") {
    sandbox.workspace_only = true;
    sandbox.root = manifest.sandbox_root.empty() ? std::filesystem::current_path()
                                                 : manifest.sandbox_root;
    auto temp = tool::ensure_sandbox_temp_dir(sandbox);
    if (!temp) {
      return fail("插件沙箱临时目录创建失败: " + temp.error().message);
    }
    sandbox_temp = *temp;
  }
  int in_pipe[2] = {-1, -1};
  int out_pipe[2] = {-1, -1};
  if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0) {
    return fail("创建插件管道失败: " + std::string{std::strerror(errno)});
  }
  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(in_pipe[0]);
    ::close(in_pipe[1]);
    ::close(out_pipe[0]);
    ::close(out_pipe[1]);
    return fail("fork 插件失败: " + std::string{std::strerror(errno)});
  }
  if (pid == 0) {
    ::dup2(in_pipe[0], STDIN_FILENO);
    ::dup2(out_pipe[1], STDOUT_FILENO);
    ::close(in_pipe[0]);
    ::close(in_pipe[1]);
    ::close(out_pipe[0]);
    ::close(out_pipe[1]);
    pi::child_process::close_inherited_fds();
    pi::child_process::scrub_sensitive_env();
    if (!sandbox_temp.empty()) {
      const std::string tmp = sandbox_temp.native();
      ::setenv("TMPDIR", tmp.c_str(), 1);
      ::setenv("TMP", tmp.c_str(), 1);
      ::setenv("TEMP", tmp.c_str(), 1);
    }
#if defined(__linux__)
    if (sandbox.workspace_only) {
      auto applied = tool::apply_bash_sandbox(sandbox);
      if (!applied) {
        const std::string message = "plugin sandbox: " + applied.error().message + "\n";
        const ssize_t ignored = ::write(STDERR_FILENO, message.data(), message.size());
        (void)ignored;
        _exit(126);
      }
    }
#endif
    std::vector<std::string> args_storage;
#if defined(__APPLE__)
    // macOS 的 sandbox-exec 必须在 exec 前包装目标进程；apply_bash_sandbox
    // 只适用于 Linux 的 fork 后 landlock。
    const bool wrap_sandbox = sandbox.workspace_only;
    if (wrap_sandbox) {
      if (::access("/usr/bin/sandbox-exec", X_OK) != 0) {
        const char message[] = "plugin sandbox: /usr/bin/sandbox-exec 不可用\n";
        const ssize_t ignored = ::write(STDERR_FILENO, message, sizeof(message) - 1);
        (void)ignored;
        _exit(126);
      }
      args_storage.push_back("/usr/bin/sandbox-exec");
      args_storage.push_back("-p");
      args_storage.push_back(tool::sandbox_exec_profile(sandbox));
    }
#else
    constexpr bool wrap_sandbox = false;
#endif
    args_storage.push_back(manifest.command);
    for (const auto& arg : manifest.args) {
      args_storage.push_back(arg);
    }
    std::vector<char*> argv;
    argv.reserve(args_storage.size() + 1);
    for (auto& arg : args_storage) {
      argv.push_back(arg.data());
    }
    argv.push_back(nullptr);
    ::execvp(wrap_sandbox ? args_storage.front().c_str() : manifest.command.c_str(), argv.data());
    _exit(127);
  }

  ::close(in_pipe[0]);
  ::close(out_pipe[1]);
  // 写端非阻塞：write_line 用 poll 限时，避免慢插件让 agent 线程卡在 write。
  if (const int flags = ::fcntl(in_pipe[1], F_GETFL, 0); flags >= 0) {
    (void)::fcntl(in_pipe[1], F_SETFL, flags | O_NONBLOCK);
  }
  auto process = std::shared_ptr<PluginProcess>(new PluginProcess());
  process->manifest_ = manifest;
  process->pid_ = pid;
  process->to_child_ = in_pipe[1];
  process->from_child_ = out_pipe[0];
  process->reader_ = std::thread([ptr = process.get()] { ptr->read_loop(); });

  auto initialized = process->request(
      "initialize", Json{{"name", "pith"}, {"version", "0.1.0"}, {"apiVersion", 1}});
  if (!initialized) {
    warnings.push_back("插件 " + manifest.name + " 初始化失败: " + initialized.error().message);
    process->stop();
    return fail(initialized.error().message);
  }
  return process;
}

bool PluginProcess::write_line(const std::string& line) {
  std::lock_guard lock(write_mutex_);
  const char* data = line.data();
  std::size_t remaining = line.size();
  while (remaining > 0) {
    pollfd pfd{to_child_, POLLOUT, 0};
    const int ready = ::poll(&pfd, 1, kWriteTimeoutMs);
    if (ready <= 0) {
      return false;
    }
    const ssize_t written = ::write(to_child_, data, remaining);
    if (written < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      return false;
    }
    if (written == 0) {
      return false;
    }
    data += written;
    remaining -= static_cast<std::size_t>(written);
  }
  return true;
}

Result<Json> PluginProcess::request(std::string_view method, const Json& params, int timeout_ms,
                                   const std::atomic_bool* abort) {
  const std::int64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
  auto promise = std::make_shared<std::promise<PendingResponse>>();
  std::future<PendingResponse> future = promise->get_future();
  {
    std::lock_guard lock(pending_mutex_);
    pending_[id] = promise;
  }
  Json message = Json::object();
  message["id"] = id;
  message["method"] = method;
  message["params"] = params;
  if (!write_line(dump_json(message) + "\n")) {
    std::lock_guard lock(pending_mutex_);
    pending_.erase(id);
    return fail("写入插件失败");
  }
  const auto deadline =
      timeout_ms > 0 ? std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms)
                     : std::chrono::steady_clock::time_point::max();
  while (true) {
    if (abort != nullptr && abort->load(std::memory_order_relaxed)) {
      std::lock_guard lock(pending_mutex_);
      pending_.erase(id);
      return fail("插件请求已中止: " + std::string{method});
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      std::lock_guard lock(pending_mutex_);
      pending_.erase(id);
      return fail("插件请求超时: " + std::string{method});
    }
    const auto slice = std::min<std::chrono::milliseconds>(
        std::chrono::milliseconds(50), std::chrono::duration_cast<std::chrono::milliseconds>(
                                           deadline - now));
    if (future.wait_for(slice) == std::future_status::ready) {
      break;
    }
  }
  return future.get().value;
}

void PluginProcess::notify(std::string_view method, const Json& params) {
  Json message = Json::object();
  message["method"] = method;
  message["params"] = params;
  write_line(dump_json(message) + "\n");
}

void PluginProcess::set_event_budget(int events_per_second, std::size_t bytes_per_second) {
  std::lock_guard lock(throttle_mutex_);
  budget_events_ = events_per_second < 0 ? 0 : events_per_second;
  budget_bytes_ = bytes_per_second;
}

void PluginProcess::notify_event(std::string_view event, const Json& payload, bool throttled) {
  const Json params{{"event", event}, {"payload", payload}};
  std::string line = dump_json(Json{{"method", "event"}, {"params", params}});
  line.push_back('\n');
  if (throttled) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(throttle_mutex_);
    if (throttle_window_.time_since_epoch().count() == 0 ||
        now - throttle_window_ >= std::chrono::seconds(1)) {
      throttle_window_ = now;
      throttle_events_ = 0;
      throttle_bytes_ = 0;
    }
    if (throttle_events_ + 1 > budget_events_ ||
        throttle_bytes_ + line.size() > budget_bytes_) {
      dropped_events_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    ++throttle_events_;
    throttle_bytes_ += line.size();
  }
  write_line(line);
}

void PluginProcess::set_ui_handler(UiHandler handler) {
  std::lock_guard lock(ui_mutex_);
  ui_handler_ = std::move(handler);
}

void PluginProcess::read_loop() {
  std::string buffer;
  char chunk[4096];
  while (!stopping_.load(std::memory_order_relaxed)) {
    const ssize_t n = ::read(from_child_, chunk, sizeof(chunk));
    if (n <= 0) {
      break;
    }
    buffer.append(chunk, static_cast<std::size_t>(n));
    if (buffer.size() > kMaxInputLineBytes && buffer.find('\n') == std::string::npos) {
      std::fprintf(stderr, "pith: 插件 %s 单行输出超过 %zu 字节，已终止\n",
                   manifest_.name.c_str(), kMaxInputLineBytes);
      ::kill(pid_, SIGKILL);
      break;
    }
    std::size_t start = 0;
    while (true) {
      const std::size_t newline = buffer.find('\n', start);
      if (newline == std::string::npos) {
        break;
      }
      const std::string line = buffer.substr(start, newline - start);
      start = newline + 1;
      if (line.empty()) {
        continue;
      }
      Json message;
      try {
        message = Json::parse(line);
      } catch (const std::exception&) {
        continue;
      }
      if (!message.is_object()) {
        continue;
      }
      const std::string method = message.value("method", "");
      const auto request_id = message.find("id");
      if (method == "ui/request" && request_id != message.end() && request_id->is_number()) {
        if (!has_capability(manifest_, "ui")) {
          Json response = Json::object();
          response["id"] = *request_id;
          response["error"] = Json{{"message", "插件未声明 ui capability"}};
          write_line(dump_json(response) + "\n");
          continue;
        }
        if (ui_blocked_.load(std::memory_order_relaxed)) {
          Json response = Json::object();
          response["id"] = *request_id;
          response["error"] = Json{{"message",
                                     "会话钩子执行期间不支持同步 UI 请求，请改用通知/异步流程"}};
          write_line(dump_json(response) + "\n");
          continue;
        }
        UiHandler handler;
        {
          std::lock_guard lock(ui_mutex_);
          handler = ui_handler_;
        }
        Json response = Json::object();
        response["id"] = *request_id;
        if (!handler) {
          response["error"] = Json{{"message", "UI 不可用"}};
        } else {
          auto result = handler(message.value("params", Json::object()));
          if (result) {
            response["result"] = *result;
          } else {
            response["error"] = Json{{"message", result.error().message}};
          }
        }
        write_line(dump_json(response) + "\n");
        continue;
      }
      const auto id_it = message.find("id");
      if (id_it == message.end() || !id_it->is_number()) {
        continue;
      }
      const std::int64_t id = id_it->get<std::int64_t>();
      std::shared_ptr<std::promise<PendingResponse>> promise;
      {
        std::lock_guard lock(pending_mutex_);
        const auto it = pending_.find(id);
        if (it == pending_.end()) {
          continue;
        }
        promise = it->second;
        pending_.erase(it);
      }
      promise->set_value(PendingResponse{parse_response(line)});
    }
    if (start > 0) {
      buffer.erase(0, start);
    }
  }
}

void PluginProcess::stop() {
  if (stopping_.exchange(true)) {
    return;
  }
  notify("shutdown", Json::object());
  if (to_child_ >= 0) {
    ::close(to_child_);
    to_child_ = -1;
  }
  if (pid_ > 0) {
    // 先给插件时间处理 shutdown 与之前的通知（如 session_shutdown），再强制终止。
    int status = 0;
    bool exited = false;
    for (int i = 0; i < 20; ++i) {
      const pid_t reaped = ::waitpid(pid_, &status, WNOHANG);
      if (reaped == pid_) {
        exited = true;
        break;
      }
      if (reaped < 0) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!exited) {
      ::kill(pid_, SIGTERM);
      // 给插件 1s 处理 SIGTERM；仍不退出则 SIGKILL，避免 stop() 永久阻塞。
      for (int i = 0; i < 100; ++i) {
        const pid_t reaped = ::waitpid(pid_, &status, WNOHANG);
        if (reaped == pid_) {
          exited = true;
          break;
        }
        if (reaped < 0) {
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      if (!exited) {
        ::kill(pid_, SIGKILL);
        ::waitpid(pid_, &status, 0);
      }
    }
    pid_ = -1;
  }
  if (from_child_ >= 0) {
    ::close(from_child_);
    from_child_ = -1;
  }
  if (reader_.joinable()) {
    reader_.join();
  }
  std::lock_guard lock(pending_mutex_);
  for (auto& [id, promise] : pending_) {
    (void)id;
    promise->set_value(PendingResponse{fail("插件已停止")});
  }
  pending_.clear();
}

std::vector<std::shared_ptr<agent::Tool>>
make_tools(const std::shared_ptr<PluginProcess>& process) {
  std::vector<std::shared_ptr<agent::Tool>> tools;
  for (const auto& spec : process->manifest().tools) {
    tools.push_back(std::make_shared<PluginTool>(process, spec));
  }
  return tools;
}

Manager::~Manager() { stop(); }

std::shared_ptr<Manager>
Manager::start(const std::filesystem::path& agent_dir, const std::filesystem::path& project_dir,
               bool load_project, const std::vector<std::filesystem::path>& explicit_paths,
               bool enabled, std::vector<std::string>& warnings,
               const std::filesystem::path& cwd, bool allow_unsigned,
               bool allow_unsandboxed_native) {
  auto manager = std::shared_ptr<Manager>(new Manager());
  if (!enabled) {
    return manager;
  }
  PluginDiscovery discovery =
      discover_plugins(agent_dir, project_dir, load_project, explicit_paths, enabled);
  warnings.insert(warnings.end(), discovery.warnings.begin(), discovery.warnings.end());
  const TrustStore trust = TrustStore::load(agent_dir, project_dir, load_project, warnings);
  for (auto manifest : discovery.plugins) {
    // 签名策略：native 默认必须验签通过；进程外允许未签名。
    const SignatureCheck check = check_signature(manifest, trust);
    auto allowed = enforce_signature(manifest, check, allow_unsigned);
    if (!allowed) {
      warnings.push_back(allowed.error().message);
      continue;
    }
    if (cwd.empty()) {
      manifest.sandbox_root = std::filesystem::current_path();
    } else {
      manifest.sandbox_root = cwd;
    }
    if (!manifest.library.empty()) {
      if (!allow_unsandboxed_native) {
        warnings.push_back("native 插件 " + manifest.name +
                           " 在 workspace 沙箱下被跳过（无法约束进程内代码）；"
                           "如确认可信，使用 --allow-unsandboxed-native-plugins");
        continue;
      }
      auto native = NativePlugin::load(manifest, warnings);
      if (!native) {
        warnings.push_back(native.error().message);
        continue;
      }
      manager->natives_.push_back(*native);
      for (const auto& tool : (*native)->tools()) {
        manager->tools_.push_back(tool);
      }
      continue;
    }
    auto process = PluginProcess::start(manifest, warnings);
    if (!process) {
      continue;
    }
    auto tools = make_tools(*process);
    manager->processes_.push_back(*process);
    for (auto& tool : tools) {
      manager->tools_.push_back(std::move(tool));
    }
  }
  return manager;
}

void Manager::stop() {
  for (auto& process : processes_) {
    process->stop();
  }
  processes_.clear();
  for (auto& native : natives_) {
    native->destroy();
  }
  natives_.clear();
  tools_.clear();
}

void Manager::notify(std::string_view event, const Json& payload) {
  const bool throttled = event == "provider_stream_event";
  for (auto& process : processes_) {
    if (has_capability(process->manifest(), "event") &&
        wants_event(process->manifest(), event)) {
      process->notify_event(event, payload, throttled);
    }
  }
  for (auto& native : natives_) {
    if (native->wants_event(event)) {
      native->dispatch_event(event, payload);
    }
  }
}

SessionEventResult Manager::intercept_session_event(std::string_view event, const Json& payload) {
  SessionEventResult result;
  result.payload = payload;
  for (auto& process : processes_) {
    if (!has_capability(process->manifest(), "event") ||
        !wants_event(process->manifest(), event)) {
      continue;
    }
    const Json before = result.payload;
    const auto started = std::chrono::steady_clock::now();
    process->set_ui_blocked(true);
    auto response = process->request(
        "session_before",
        Json{{"event", std::string{event}}, {"payload", result.payload}}, 2000);
    process->set_ui_blocked(false);
    // 插件未实现该协议或超时：按放行处理，避免会话被坏插件卡死。
    if (!response) {
      record_hook(PluginHookRecord{std::string{event}, process->manifest().name, "error", {},
                                   "请求失败/超时", elapsed_us(started)});
      continue;
    }
    const bool allow = response->value("allow", true) && !response->value("cancel", false);
    if (!allow) {
      result.allow = false;
      result.reason =
          response->value("reason", "插件取消了 " + std::string{event});
      record_hook(PluginHookRecord{std::string{event}, process->manifest().name, "cancel", {},
                                   result.reason, elapsed_us(started)});
      return result;
    }
    if (const auto it = response->find("payload");
        it != response->end() && it->is_object()) {
      result.payload = *it;
      const auto fields = changed_fields(before, result.payload);
      if (!fields.empty()) {
        record_hook(PluginHookRecord{std::string{event}, process->manifest().name, "rewrite",
                                     fields, {}, elapsed_us(started)});
      }
    }
  }
  for (auto& native : natives_) {
    const auto started = std::chrono::steady_clock::now();
    if (native->dispatch_event(event, result.payload) > 0) {
      result.allow = false;
      result.reason = "插件取消了 " + std::string{event};
      record_hook(PluginHookRecord{std::string{event}, native->name(), "cancel", {}, result.reason,
                                   elapsed_us(started)});
      return result;
    }
  }
  return result;
}

std::vector<PluginCommandSpec> Manager::commands() const {
  std::vector<PluginCommandSpec> out;
  for (const auto& process : processes_) {
    for (const auto& command : process->manifest().commands) {
      const bool exists = std::any_of(out.begin(), out.end(),
                                      [&](const PluginCommandSpec& item) {
                                        return item.name == command.name;
                                      });
      if (!exists) {
        out.push_back(command);
      }
    }
  }
  return out;
}

bool Manager::has_command(std::string_view name) const {
  for (const auto& process : processes_) {
    for (const auto& command : process->manifest().commands) {
      if (command.name == name) {
        return true;
      }
    }
  }
  return false;
}

Manager::CommandResult Manager::execute_command(std::string_view name,
                                                std::string_view arguments) {
  for (const auto& process : processes_) {
    const bool owns = std::any_of(
        process->manifest().commands.begin(), process->manifest().commands.end(),
        [&](const PluginCommandSpec& command) { return command.name == name; });
    if (!owns) {
      continue;
    }
    CommandResult out;
    out.found = true;
    auto response = process->request(
        "command/execute",
        Json{{"name", std::string{name}}, {"arguments", std::string{arguments}}}, 60000);
    if (!response) {
      out.error = response.error().message;
    } else if (response->is_object()) {
      out.result = std::move(*response);
    } else {
      out.result = Json{{"message", dump_json(*response)}};
    }
    return out;
  }
  return {};
}

std::vector<PluginKeySpec> Manager::keybindings() const {
  std::vector<PluginKeySpec> out;
  for (const auto& process : processes_) {
    for (const auto& binding : process->manifest().keybindings) {
      const bool exists = std::any_of(out.begin(), out.end(), [&](const PluginKeySpec& item) {
        return item.key == binding.key;
      });
      if (!exists) {
        out.push_back(binding);
      }
    }
  }
  return out;
}

bool Manager::has_event_plugins() const noexcept {
  for (const auto& process : processes_) {
    if (has_capability(process->manifest(), "event")) {
      return true;
    }
  }
  for (const auto& native : natives_) {
    if (native->event_capable()) {
      return true;
    }
  }
  return false;
}

void Manager::set_stream_budget(int events_per_second, std::size_t bytes_per_second) {
  for (auto& process : processes_) {
    process->set_event_budget(events_per_second, bytes_per_second);
  }
}

std::uint64_t Manager::dropped_events() const noexcept {
  std::uint64_t total = 0;
  for (const auto& process : processes_) {
    total += process->dropped_events();
  }
  return total;
}

bool Manager::has_event_subscribers(std::string_view event) const noexcept {
  for (const auto& process : processes_) {
    if (has_capability(process->manifest(), "event") &&
        wants_event(process->manifest(), event)) {
      return true;
    }
  }
  for (const auto& native : natives_) {
    if (native->event_capable() && native->wants_event(event)) {
      return true;
    }
  }
  return false;
}

Json Manager::intercept_provider_request(const Json& payload) {
  Json current = payload;
  for (auto& process : processes_) {
    if (!has_capability(process->manifest(), "event") ||
        !wants_event(process->manifest(), "before_provider_request")) {
      continue;
    }
    const Json before = current;
    const auto started = std::chrono::steady_clock::now();
    process->set_ui_blocked(true);
    auto response =
        process->request("before_provider_request", Json{{"payload", current}}, 2000);
    process->set_ui_blocked(false);
    // 未实现/超时/报错：保持原请求，避免坏插件阻断对话。
    if (!response) {
      record_hook(PluginHookRecord{"before_provider_request", process->manifest().name, "error", {},
                                   "请求失败/超时", elapsed_us(started)});
      continue;
    }
    if (const auto it = response->find("payload");
        it != response->end() && it->is_object()) {
      current = *it;
      const auto fields = changed_fields(before, current);
      if (!fields.empty()) {
        record_hook(PluginHookRecord{"before_provider_request", process->manifest().name,
                                     "rewrite", fields, {}, elapsed_us(started)});
      }
    }
  }
  for (auto& native : natives_) {
    native->dispatch_event("before_provider_request", current);
  }
  return current;
}

Json Manager::intercept_context(const Json& messages) {
  Json current = messages;
  for (auto& process : processes_) {
    if (!has_capability(process->manifest(), "event") ||
        !wants_event(process->manifest(), "context")) {
      continue;
    }
    const Json before = current;
    const auto started = std::chrono::steady_clock::now();
    process->set_ui_blocked(true);
    auto response = process->request("context", Json{{"messages", current}}, 2000);
    process->set_ui_blocked(false);
    if (!response) {
      record_hook(PluginHookRecord{"context", process->manifest().name, "error", {},
                                   "请求失败/超时", elapsed_us(started)});
      continue;
    }
    if (const auto it = response->find("messages");
        it != response->end() && it->is_array()) {
      current = *it;
      const auto fields = changed_fields(before, current);
      if (!fields.empty()) {
        record_hook(PluginHookRecord{"context", process->manifest().name, "rewrite", fields, {},
                                     elapsed_us(started)});
      }
    }
  }
  for (auto& native : natives_) {
    native->dispatch_event("context", Json{{"messages", current}});
  }
  return current;
}

Json Manager::discover_resources(const Json& payload) {
  Json out = Json{{"skillPaths", Json::array()},
                  {"promptPaths", Json::array()},
                  {"themePaths", Json::array()}};
  const auto append_unique = [&out](std::string_view key, const Json& items) {
    for (const auto& item : items) {
      if (!item.is_string()) {
        continue;
      }
      const std::string value = item.get<std::string>();
      Json& target = out[std::string{key}];
      bool exists = false;
      for (const auto& current : target) {
        if (current.is_string() && current.get<std::string>() == value) {
          exists = true;
          break;
        }
      }
      if (!exists) {
        target.push_back(value);
      }
    }
  };
  for (auto& process : processes_) {
    if (!has_capability(process->manifest(), "event") ||
        !wants_event(process->manifest(), "resources_discover")) {
      continue;
    }
    const auto started = std::chrono::steady_clock::now();
    process->set_ui_blocked(true);
    auto response = process->request("resources_discover", payload, 2000);
    process->set_ui_blocked(false);
    if (!response) {
      record_hook(PluginHookRecord{"resources_discover", process->manifest().name, "error", {},
                                   "请求失败/超时", elapsed_us(started)});
      continue;
    }
    for (const std::string_view key : {"skillPaths", "promptPaths", "themePaths"}) {
      if (const auto it = response->find(std::string{key});
          it != response->end() && it->is_array()) {
        append_unique(key, *it);
      }
    }
  }
  for (auto& native : natives_) {
    native->dispatch_event("resources_discover", payload);
  }
  return out;
}

Result<Json> Manager::intercept_tool(std::string_view tool, const Json& arguments) {
  Json current = arguments;
  for (auto& process : processes_) {
    if (!has_capability(process->manifest(), "tool")) {
      continue;
    }
    const auto started = std::chrono::steady_clock::now();
    process->set_ui_blocked(true);
    auto response = process->request(
        "tool_call", Json{{"tool", tool}, {"arguments", current}}, 2000);
    process->set_ui_blocked(false);
    const auto elapsed = elapsed_us(started);
    if (!response) {
      record_hook(PluginHookRecord{"tool_call", process->manifest().name, "error", {},
                                   "请求失败/超时", elapsed});
      continue;
    }
    if (!response->value("allow", true)) {
      const std::string reason = response->value("reason", "插件拒绝了工具调用");
      record_hook(PluginHookRecord{"tool_call", process->manifest().name, "deny", {}, reason,
                                   elapsed});
      return fail(reason);
    }
    if (const auto it = response->find("arguments");
        it != response->end() && it->is_object() && *it != current) {
      current = *it;
      record_hook(PluginHookRecord{"tool_call", process->manifest().name, "rewrite",
                                   {"arguments"}, std::string{tool}, elapsed});
    }
  }
  return current;
}

void Manager::set_hook_observer(std::function<void(const PluginHookRecord&)> observer) {
  std::lock_guard lock(hooks_mutex_);
  hook_observer_ = std::move(observer);
}

std::vector<PluginHookRecord> Manager::recent_hooks() const {
  std::lock_guard lock(hooks_mutex_);
  return hooks_;
}

void Manager::record_hook(PluginHookRecord record) {
  std::function<void(const PluginHookRecord&)> observer;
  {
    std::lock_guard lock(hooks_mutex_);
    hooks_.push_back(record);
    if (hooks_.size() > 200) {
      hooks_.erase(hooks_.begin());
    }
    observer = hook_observer_;
  }
  if (observer) {
    observer(record);
  }
}

void Manager::set_ui_handler(UiHandler handler) {
  for (auto& process : processes_) {
    process->set_ui_handler(handler);
  }
  for (auto& native : natives_) {
    native->set_ui_handler(handler);
  }
}

} // namespace pi::plugin
