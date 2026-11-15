#pragma once

// 工具接口与注册表。
//
// agent loop 只依赖这个抽象；具体工具（bash/read/write/...）在
// src/tool/ 下实现并注册。工具永远拿到"不可信参数"，必须自行校验。

#include "provider/types.hpp"
#include "tool/sandbox.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pi::agent {

using Json = provider::Json;

// 同一批 tool call 的执行方式：
//   - Sequential：前一个执行完才准备/执行下一个（默认，兼容有副作用的工具）；
//   - Parallel：整批先顺序准备（校验 + before hook），再并发执行。
enum class ToolExecutionMode { Sequential, Parallel };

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
};

struct ToolContext {
  std::filesystem::path cwd;
  const std::atomic_bool* abort = nullptr;
  tool::SandboxConfig sandbox;
};

// 工具执行过程中的增量输出（bash 等）。回调在工具执行线程同步调用。
using ToolUpdateCallback = std::function<void(std::string_view chunk)>;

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

  // 按谓词保留工具；重建名称索引。
  void retain(const std::function<bool(const Tool&)>& keep);

  [[nodiscard]] Tool* find(std::string_view name);
  [[nodiscard]] std::vector<provider::ToolSpec> specs() const;
  [[nodiscard]] std::size_t size() const noexcept { return tools_.size(); }

private:
  std::vector<std::shared_ptr<Tool>> tools_;
  std::unordered_map<std::string, std::size_t> index_;
};

} // namespace pi::agent
