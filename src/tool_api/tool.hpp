#pragma once

// 工具接口与注册表。
//
// agent loop 只依赖这个抽象；具体工具（bash/read/write/...）在
// src/tool/ 下实现并注册。工具永远拿到"不可信参数"，必须自行校验。

#include "base/json.hpp"
#include "base/tool_spec.hpp"
#include "tool_api/sandbox.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace pi::agent {

using Json = pi::Json;

class ToolRegistry;

// 同一批 tool call 的执行方式：
//   - Sequential：前一个执行完才准备/执行下一个（默认，兼容有副作用的工具）；
//   - Parallel：整批先顺序准备（校验 + before hook），再并发执行。
enum class ToolExecutionMode { Sequential, Parallel };

// 工具如何到达模型（对齐 pi）：
//   - Direct：注册即声明给模型；
//   - ModelOnly：声明给模型，但不允许工具内部调用；
//   - Codemode：默认不声明，可被嵌套调用/搜索；
//   - Deferred：默认不声明，由 tool_search 加载；
//   - Hidden：注册但不可达。
enum class ToolExposure { Direct, ModelOnly, Codemode, Deferred, Hidden };

struct ToolAnnotations {
  bool read_only = false;
  bool destructive = false;
  bool idempotent = false;
  bool open_world = false;
};

struct ToolResult {
  ToolResult() = default;
  ToolResult(std::string text_, bool is_error_ = false, Json details_ = Json::object(),
             std::vector<Json> content_ = {})
      : text(std::move(text_)), is_error(is_error_), details(std::move(details_)),
        content(std::move(content_)) {}

  std::string text;
  bool is_error = false;
  Json details = Json::object();
  // 可选富内容块（text/image）；为空时使用 text。
  std::vector<Json> content;
  // 工具内部再调工具的记录；形如 {"calls":[...],"complete":true}。
  Json nested_calls = Json::object();
  // 执行耗时（毫秒，monotonic）；-1 表示未测量。
  std::int64_t duration_ms = -1;
};

// 工具执行过程中的增量输出（bash 等）。回调在工具执行线程同步调用。
using ToolUpdateCallback = std::function<void(std::string_view chunk)>;

struct ToolContext {
  std::filesystem::path cwd;
  const std::atomic_bool* abort = nullptr;
  tool::SandboxConfig sandbox;
  // 嵌套调用：工具内部再调用其他工具（codemode 等）。由 agent loop 注入。
  using NestedExecute =
      std::function<ToolResult(const std::string& name, const Json& arguments,
                               const ToolUpdateCallback& on_update)>;
  NestedExecute execute_tool;
  // 工具集合变化后通知宿主（写入会话的 system.toolsAdded/toolsRemoved）。
  std::function<void()> on_tools_changed;
  // 供 tool_search 等工具查询/激活未声明的工具；由 agent loop 注入。
  ToolRegistry* registry = nullptr;
};

class Tool {
public:
  virtual ~Tool() = default;

  [[nodiscard]] virtual std::string_view name() const noexcept = 0;
  [[nodiscard]] virtual std::string_view description() const noexcept = 0;
  // JSON Schema，顶层必须是 object。
  [[nodiscard]] virtual Json parameters() const = 0;

  // 是否允许与其他工具并发执行。只读或线程安全的工具可返回 Parallel；
  // 默认 Sequential，避免扩展/MCP 等有副作用或非线程安全的实现被并发调用。
  [[nodiscard]] virtual ToolExecutionMode execution_mode() const noexcept {
    return ToolExecutionMode::Sequential;
  }

  // 工具如何到达模型；默认直接声明。
  [[nodiscard]] virtual ToolExposure exposure() const noexcept { return ToolExposure::Direct; }
  // 分组名（例如 mcp__github），用于 tools 展示与检索。
  [[nodiscard]] virtual std::string_view namespace_name() const noexcept { return {}; }
  [[nodiscard]] virtual ToolAnnotations annotations() const noexcept { return {}; }
  // 当前是否应出现在请求/工具列表中（例如没有延迟工具时隐藏 tool_search）。
  [[nodiscard]] virtual bool available() const { return true; }

  virtual ToolResult execute(const Json& arguments, const ToolContext& context) = 0;

  // 支持流式输出的工具覆盖此方法；默认忽略回调并走 execute。
  virtual ToolResult execute_with_updates(const Json& arguments, const ToolContext& context,
                                          const ToolUpdateCallback& on_update) {
    (void)on_update;
    return execute(arguments, context);
  }
};

class ToolRegistry {
public:
  void add(std::shared_ptr<Tool> tool);

  // 按谓词保留工具；重建名称索引与活跃集合。
  void retain(const std::function<bool(const Tool&)>& keep);

  [[nodiscard]] Tool* find(std::string_view name);
  // 发给模型的工具（活跃且 available）。
  [[nodiscard]] std::vector<ToolSpec> specs() const;
  // 全部已注册工具（用于 /tools、诊断）。
  [[nodiscard]] std::vector<ToolSpec> all_specs() const;
  [[nodiscard]] std::vector<const Tool*> all_tools() const;
  // 未激活、等待 tool_search 加载的工具。
  [[nodiscard]] std::vector<Tool*> deferred_tools() const;
  [[nodiscard]] bool has_deferred() const;
  [[nodiscard]] bool is_active(std::string_view name) const;
  // 由 tool_search 调用；Hidden 工具拒绝激活。
  bool activate(std::string_view name);

  [[nodiscard]] std::size_t size() const noexcept { return tools_.size(); }

private:
  [[nodiscard]] static bool auto_active(ToolExposure exposure) noexcept {
    return exposure == ToolExposure::Direct || exposure == ToolExposure::ModelOnly;
  }

  std::vector<std::shared_ptr<Tool>> tools_;
  std::unordered_map<std::string, std::size_t> index_;
  mutable std::mutex active_mutex_;
  std::unordered_set<std::string> active_;
};

} // namespace pi::agent
