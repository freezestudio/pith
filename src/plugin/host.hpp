#pragma once

// 进程外插件宿主：子进程 + 逐行 JSON 请求/响应。
//
// 协议：
//   {"id":1,"method":"initialize","params":{...}} -> {"id":1,"result":{...}}
//   {"id":2,"method":"tool/execute","params":{"name":...,"arguments":{...}}}
//   {"id":3,"method":"shutdown"}（通知，无响应）

#include "tool_api/tool.hpp"
#include "plugin/manifest.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace pi::platform {
class ChildProcess;
}

namespace pi::plugin {

// libc++ 的 C++26 std::expected 比较约束会与 nlohmann 的模板 operator== 相互递归；
// 把 expected 包一层，避免它成为 unordered_map 值类型的一部分。
struct PendingResponse {
  Result<Json> value;
};

// 插件 UI 请求：输入 request JSON，返回 result JSON。
using UiHandler = std::function<Result<Json>(const Json& request)>;

// 插件钩子诊断记录（仅记录取消/改写/错误等有效动作）。
struct PluginHookRecord {
  std::string hook;
  std::string plugin;
  std::string action; // cancel / rewrite / deny / error
  std::vector<std::string> fields;
  std::string detail;
  std::int64_t duration_us = 0;
};

// 会话前置事件（session_before_*）的拦截结果。
struct SessionEventResult {
  bool allow = true;
  std::string reason;
  Json payload;
};

class PluginProcess {
public:
  ~PluginProcess();
  PluginProcess(const PluginProcess&) = delete;
  PluginProcess& operator=(const PluginProcess&) = delete;

  [[nodiscard]] static Result<std::shared_ptr<PluginProcess>>
  start(const PluginManifest& manifest, std::vector<std::string>& warnings);

  // timeout_ms <= 0 表示不设超时；abort 非空时每 50ms 检查一次。
  [[nodiscard]] Result<Json> request(std::string_view method, const Json& params,
                                     int timeout_ms = 5000,
                                     const std::atomic_bool* abort = nullptr);
  // session/context/provider 钩子在主线程等待插件响应时，插件不能再同步请求 UI，
  // 否则双方互等；此标记让 UI 请求快速失败而不是挂起。
  void set_ui_blocked(bool blocked) noexcept {
    ui_blocked_.store(blocked, std::memory_order_relaxed);
  }
  void notify(std::string_view method, const Json& params);
  // 向插件发送事件通知：params = {"event":..., "payload":...}。
  // throttled=true 时按事件/字节预算丢弃，防止慢插件阻塞宿主。
  void notify_event(std::string_view event, const Json& payload, bool throttled = false);
  // 设置节流预算（每秒事件数/字节数）。
  void set_event_budget(int events_per_second, std::size_t bytes_per_second);
  [[nodiscard]] std::uint64_t dropped_events() const noexcept {
    return dropped_events_.load(std::memory_order_relaxed);
  }
  void set_ui_handler(UiHandler handler);
  void stop();

  [[nodiscard]] const PluginManifest& manifest() const noexcept { return manifest_; }

private:
  PluginProcess() = default;
  void read_loop();
  bool write_line(const std::string& line);

  PluginManifest manifest_;
  std::unique_ptr<platform::ChildProcess> process_;
  std::thread reader_;
  std::mutex write_mutex_;
  std::mutex pending_mutex_;
  std::condition_variable pending_cv_;
  std::unordered_map<std::int64_t, std::shared_ptr<std::promise<PendingResponse>>> pending_;
  std::atomic<std::int64_t> next_id_{1};
  std::atomic_bool stopping_{false};
  mutable std::mutex ui_mutex_;
  UiHandler ui_handler_;
  std::atomic_bool ui_blocked_{false};

  mutable std::mutex throttle_mutex_;
  std::chrono::steady_clock::time_point throttle_window_{};
  int throttle_events_ = 0;
  std::size_t throttle_bytes_ = 0;
  int budget_events_ = 500;
  std::size_t budget_bytes_ = 2 * 1024 * 1024;
  std::atomic<std::uint64_t> dropped_events_{0};
};

// 把清单中的工具包装成 agent::Tool；进程保持共享。
[[nodiscard]] std::vector<std::shared_ptr<agent::Tool>>
make_tools(const std::shared_ptr<PluginProcess>& process);

// 发现、启动并聚合插件工具。
class NativePlugin;

class Manager {
public:
  ~Manager();
  Manager(const Manager&) = delete;
  Manager& operator=(const Manager&) = delete;

  [[nodiscard]] static std::shared_ptr<Manager>
  start(const std::filesystem::path& agent_dir, const std::filesystem::path& project_dir,
        bool load_project, const std::vector<std::filesystem::path>& explicit_paths, bool enabled,
        std::vector<std::string>& warnings, const std::filesystem::path& cwd = {},
        bool allow_unsigned = false, bool allow_unsandboxed_native = true);

  [[nodiscard]] const std::vector<std::shared_ptr<agent::Tool>>& tools() const noexcept {
    return tools_;
  }
  // 广播事件给所有已启动插件。
  void notify(std::string_view event, const Json& payload);
  // 拦截会话前置事件；allow=false 时调用方应取消操作。
  [[nodiscard]] SessionEventResult intercept_session_event(std::string_view event,
                                                           const Json& payload);
  // provider 请求前置钩子：插件返回的 payload 会合并回请求。
  [[nodiscard]] Json intercept_provider_request(const Json& payload);
  // context 事件：每次 LLM 请求前修改消息列表（不含 system）。
  [[nodiscard]] Json intercept_context(const Json& messages);
  // resources_discover：聚合插件提供的 skill/prompt/theme 路径。
  [[nodiscard]] Json discover_resources(const Json& payload);
  // 是否有可改写请求的进程外插件；没有时调用方可跳过序列化。
  [[nodiscard]] bool has_event_plugins() const noexcept;
  // 是否有插件订阅指定事件（考虑 manifest events 过滤）。
  [[nodiscard]] bool has_event_subscribers(std::string_view event) const noexcept;
  // 流事件预算（默认 500 事件/秒、2 MiB/秒）；测试可降低。
  void set_stream_budget(int events_per_second, std::size_t bytes_per_second);
  [[nodiscard]] std::uint64_t dropped_events() const noexcept;
  // 设置所有插件的 UI handler。
  void set_ui_handler(UiHandler handler);
  // 询问插件是否允许/修改工具参数；无插件返回原参数。
  [[nodiscard]] Result<Json> intercept_tool(std::string_view tool, const Json& arguments);

  // 插件命令：/name 执行插件侧的 command/execute。
  [[nodiscard]] std::vector<PluginCommandSpec> commands() const;
  [[nodiscard]] bool has_command(std::string_view name) const;
  struct CommandResult {
    bool found = false;
    Json result = Json::object();
    std::string error;
  };
  [[nodiscard]] CommandResult execute_command(std::string_view name, std::string_view arguments);
  // 插件声明的快捷键（key 为规范化前的字符串，command 为命令名）。
  [[nodiscard]] std::vector<PluginKeySpec> keybindings() const;
  // 诊断：设置/清空钩子记录观察者，并读取最近记录（最多 200 条）。
  void set_hook_observer(std::function<void(const PluginHookRecord&)> observer);
  [[nodiscard]] std::vector<PluginHookRecord> recent_hooks() const;
  void stop();

private:
  Manager() = default;
  std::vector<std::shared_ptr<PluginProcess>> processes_;
  std::vector<std::shared_ptr<NativePlugin>> natives_;
  std::vector<std::shared_ptr<agent::Tool>> tools_;
  void record_hook(PluginHookRecord record);

  mutable std::mutex hooks_mutex_;
  std::vector<PluginHookRecord> hooks_;
  std::function<void(const PluginHookRecord&)> hook_observer_;
};

} // namespace pi::plugin
