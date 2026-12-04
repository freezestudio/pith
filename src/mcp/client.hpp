#pragma once

// MCP 客户端与工具适配。
//
// 支持 mcp.json 的 stdio server（command/args/env）与 streamable HTTP
// （url/headers），实现 initialize、tools/list、tools/call、prompts 与
// resources。

#include "base/error.hpp"
#include "tool_api/tool.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pi::platform {
class ChildProcess;
}

namespace pi::mcp {

struct ServerConfig {
  std::string name;
  // stdio
  std::string command;
  std::vector<std::string> args;
  std::vector<std::pair<std::string, std::string>> env;
  // streamable HTTP
  std::string url;
  std::vector<std::pair<std::string, std::string>> headers;
  bool enabled = true;
  // 定义该 server 的 mcp.json 路径（由 load_all_configs 填充）。
  std::string source;

  [[nodiscard]] bool is_http() const noexcept { return !url.empty(); }
};

// 读取 <agent-dir>/mcp.json 与 <project-dir>/mcp.json；后者同名覆盖。
// 只返回已启用且可运行的 server。
[[nodiscard]] std::vector<ServerConfig> load_configs(const std::filesystem::path& agent_dir,
                                                     const std::filesystem::path& project_dir,
                                                     std::vector<std::string>& warnings,
                                                     bool load_project = true);

// 同上，但保留 disabled 条目，并填充 ServerConfig::source。
[[nodiscard]] std::vector<ServerConfig> load_all_configs(const std::filesystem::path& agent_dir,
                                                         const std::filesystem::path& project_dir,
                                                         std::vector<std::string>& warnings,
                                                         bool load_project = true);

struct CallResult {
  // 模型可见文本（已按 20 KB 中截）。
  std::string text;
  bool is_error = false;
  // 富内容块（text/image），交给 ToolResult.content 进入会话。
  std::vector<agent::Json> content;
  // truncation / fullOutputPath / structuredContent 等诊断信息。
  agent::Json details = agent::Json::object();
};

// 把 tools/call 的 CallToolResult 转成模型可见结果：
// text 分块合并、image 保留、structuredContent 进 details、超长中截到临时文件。
[[nodiscard]] CallResult convert_call_result(const agent::Json& result);

// mcp__<server>__<tool>，按 provider 限制做字符规范化与 64 字符截断。
[[nodiscard]] std::string mcp_tool_name(std::string_view server, std::string_view tool);

struct PromptArgument {
  std::string name;
  std::string description;
  bool required = false;
};

struct PromptInfo {
  std::string server;
  std::string name;
  std::string description;
  std::vector<PromptArgument> arguments;
  // 暴露给斜杠命令的名字（不含前导 /）：mcp__<server>__<prompt>。
  std::string command;
};

class Client {
public:
  ~Client();

  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;

  [[nodiscard]] static std::shared_ptr<Client> start(const ServerConfig& config,
                                                     std::vector<std::string>& warnings);

  [[nodiscard]] std::vector<agent::Json> list_tools();

  [[nodiscard]] CallResult call_tool(const std::string& name, const agent::Json& arguments,
                                     const std::atomic_bool* abort);

  [[nodiscard]] const std::string& name() const noexcept { return name_; }
  [[nodiscard]] bool resources_capable() const noexcept { return resources_capable_; }
  [[nodiscard]] bool prompts_capable() const noexcept { return prompts_capable_; }
  [[nodiscard]] agent::Json list_prompts(const std::string& cursor, const std::atomic_bool* abort);
  [[nodiscard]] agent::Json get_prompt(const std::string& name, const agent::Json& arguments,
                                       const std::atomic_bool* abort);
  [[nodiscard]] agent::Json list_resources(const std::string& cursor,
                                           const std::atomic_bool* abort);
  [[nodiscard]] agent::Json list_resource_templates(const std::string& cursor,
                                                    const std::atomic_bool* abort);
  [[nodiscard]] agent::Json read_resource(const std::string& uri, const std::atomic_bool* abort);

  void stop();

private:
  Client() = default;

  struct Pending;
  [[nodiscard]] agent::Json request(const std::string& method, agent::Json params,
                                    std::int64_t timeout_ms, const std::atomic_bool* abort);
  [[nodiscard]] agent::Json http_request(const std::string& method, agent::Json params,
                                         std::int64_t timeout_ms, const std::atomic_bool* abort);
  void http_notification(const std::string& method, agent::Json params);
  void write_line(const std::string& line);
  void reader_loop();

  std::string name_;
  bool http_ = false;
  std::string url_;
  std::vector<std::pair<std::string, std::string>> headers_;
  std::string session_id_;
  bool resources_capable_ = false;
  bool prompts_capable_ = false;
  std::unique_ptr<platform::ChildProcess> process_;
  std::atomic_bool closed_{false};
  std::atomic<std::int64_t> next_id_{1};
  std::mutex session_mutex_;

  std::mutex write_mutex_;
  std::mutex pending_mutex_;
  std::condition_variable pending_cv_;
  std::unordered_map<std::int64_t, std::shared_ptr<Pending>> pending_;
  std::thread reader_;
};

class Manager {
public:
  ~Manager();

  Manager(const Manager&) = delete;
  Manager& operator=(const Manager&) = delete;

  [[nodiscard]] static std::shared_ptr<Manager>
  start(const std::filesystem::path& agent_dir, const std::filesystem::path& project_dir,
        bool enabled, std::vector<std::string>& warnings, bool load_project = true);

  [[nodiscard]] const std::vector<std::shared_ptr<agent::Tool>>& tools() const noexcept {
    return tools_;
  }
  [[nodiscard]] const std::vector<PromptInfo>& prompts() const noexcept { return prompts_; }

  // 调用 prompts/get 并把返回消息拼成一段文本。
  [[nodiscard]] Result<std::string>
  get_prompt(const std::string& server, const std::string& name, const agent::Json& arguments,
             const std::atomic_bool* abort = nullptr);

  void stop();

private:
  Manager() = default;

  std::vector<std::shared_ptr<Client>> clients_;
  std::vector<std::shared_ptr<agent::Tool>> tools_;
  std::vector<PromptInfo> prompts_;
};

} // namespace pi::mcp
