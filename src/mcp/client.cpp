#include "mcp/client.hpp"

#include "provider/http.hpp"
#include "provider/retry.hpp"
#include "util/sse.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

namespace pi::mcp {

namespace {

using pi::agent::Json;

constexpr std::int64_t kHandshakeTimeoutMs = 20'000;
constexpr std::int64_t kToolCallTimeoutMs = 300'000;

std::string string_or(const Json& object, const char* key, std::string fallback = {}) {
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>() : std::move(fallback);
}

std::string resolve_env(std::string value) {
  if (value.starts_with("${") && value.ends_with("}")) {
    const std::string name = value.substr(2, value.size() - 3);
    const char* env = std::getenv(name.c_str());
    return env == nullptr ? std::string{} : std::string{env};
  }
  if (value.starts_with("$") && value.size() > 1) {
    const char* env = std::getenv(value.c_str() + 1);
    return env == nullptr ? std::string{} : std::string{env};
  }
  return value;
}

std::vector<ServerConfig> load_file(const std::filesystem::path& path,
                                    std::vector<std::string>& warnings) {
  std::vector<ServerConfig> out;
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return out;
  }
  Json root;
  try {
    root = Json::parse(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  } catch (const std::exception& e) {
    warnings.push_back(path.generic_string() + ": JSON 解析失败: " + e.what());
    return out;
  }
  const auto servers = root.find("mcpServers");
  if (servers == root.end() || !servers->is_object()) {
    return out;
  }
  for (auto it = servers->begin(); it != servers->end(); ++it) {
    if (!it->is_object()) {
      continue;
    }
    ServerConfig config;
    config.name = it.key();
    config.command = string_or(*it, "command");
    config.url = string_or(*it, "url");
    const std::string type = string_or(*it, "type");
    if (type == "sse") {
      warnings.push_back("mcp: 跳过 " + config.name + "（不支持旧 SSE transport）");
      continue;
    }
    if (const auto headers = it->find("headers"); headers != it->end() && headers->is_object()) {
      for (auto header = headers->begin(); header != headers->end(); ++header) {
        if (header->is_string()) {
          config.headers.emplace_back(header.key(), resolve_env(header->get<std::string>()));
        }
      }
    }
    if (const auto args = it->find("args"); args != it->end() && args->is_array()) {
      for (const auto& arg : *args) {
        if (arg.is_string()) {
          config.args.push_back(arg.get<std::string>());
        }
      }
    }
    if (const auto env = it->find("env"); env != it->end() && env->is_object()) {
      for (auto env_it = env->begin(); env_it != env->end(); ++env_it) {
        if (env_it->is_string()) {
          config.env.emplace_back(env_it.key(), env_it->get<std::string>());
        }
      }
    }
    const auto enabled = it->find("enabled");
    config.enabled = enabled == it->end() || !enabled->is_boolean() || enabled->get<bool>();

    out.push_back(std::move(config));
  }
  return out;
}

std::string mcp_tool_name(const std::string& server, const std::string& tool) {
  return "mcp__" + server + "__" + tool;
}

} // namespace

std::vector<ServerConfig> load_configs(const std::filesystem::path& agent_dir,
                                       const std::filesystem::path& cwd,
                                       std::vector<std::string>& warnings) {
  std::map<std::string, ServerConfig> merged;
  if (!agent_dir.empty()) {
    for (auto& config : load_file(agent_dir / "mcp.json", warnings)) {
      if (config.command.empty() && config.url.empty()) {
        continue;
      }
      merged[config.name] = std::move(config);
    }
  }
  if (!cwd.empty()) {
    for (auto& config : load_file(cwd / ".pi" / "mcp.json", warnings)) {
      // 项目条目整体覆盖同名 server；没有 command 的条目只覆盖 enabled。
      const auto existing = merged.find(config.name);
      if (config.command.empty() && config.url.empty()) {
        if (existing != merged.end()) {
          existing->second.enabled = config.enabled;
        }
        continue;
      }
      merged[config.name] = std::move(config);
    }
  }

  std::vector<ServerConfig> out;
  for (auto& [name, config] : merged) {
    (void)name;
    if (config.enabled && (!config.command.empty() || !config.url.empty())) {
      out.push_back(std::move(config));
    }
  }
  return out;
}

struct Client::Pending {
  bool done = false;
  Json result = Json::object();
  std::string error;
};

Client::~Client() {
  stop();
}

void Client::write_line(const std::string& line) {
  std::lock_guard lock(write_mutex_);
  if (to_child_ < 0) {
    throw std::runtime_error("MCP server 未运行: " + name_);
  }
  std::string data = line + "\n";
  std::size_t sent = 0;
  while (sent < data.size()) {
    const ssize_t n = ::write(to_child_, data.data() + sent, data.size() - sent);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      throw std::runtime_error("写入 MCP server 失败: " + std::string{std::strerror(errno)});
    }
    sent += static_cast<std::size_t>(n);
  }
}

void Client::reader_loop() {
  std::string buffer;
  char chunk[8192];
  while (true) {
    const ssize_t n = ::read(from_child_, chunk, sizeof(chunk));
    if (n <= 0) {
      break;
    }
    buffer.append(chunk, static_cast<std::size_t>(n));
    std::size_t start = 0;
    while (true) {
      const std::size_t newline = buffer.find('\n', start);
      if (newline == std::string::npos) {
        break;
      }
      std::string line = buffer.substr(start, newline - start);
      start = newline + 1;
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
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
      const auto id = message.find("id");
      if (id == message.end() || !id->is_number_integer()) {
        continue; // notification
      }
      const std::int64_t request_id = id->get<std::int64_t>();
      std::shared_ptr<Pending> pending;
      {
        std::lock_guard lock(pending_mutex_);
        const auto it = pending_.find(request_id);
        if (it != pending_.end()) {
          pending = it->second;
        }
      }
      if (!pending) {
        continue;
      }
      std::lock_guard lock(pending_mutex_);
      if (const auto error = message.find("error"); error != message.end()) {
        pending->error =
            error->is_object() ? error->value("message", error->dump()) : error->dump();
      } else if (const auto result = message.find("result"); result != message.end()) {
        pending->result = *result;
      } else {
        pending->result = Json::object();
      }
      pending->done = true;
      pending_cv_.notify_all();
    }
    buffer.erase(0, start);
  }

  closed_.store(true);
  {
    std::lock_guard lock(pending_mutex_);
    for (auto& [id, pending] : pending_) {
      (void)id;
      pending->error = "MCP server 已退出: " + name_;
      pending->done = true;
    }
  }
  pending_cv_.notify_all();
}

Json Client::request(const std::string& method, Json params, std::int64_t timeout_ms,
                     const std::atomic_bool* abort) {
  if (http_) {
    return http_request(method, std::move(params), timeout_ms, abort);
  }

  auto pending = std::make_shared<Pending>();
  std::int64_t id = 0;
  {
    std::lock_guard lock(pending_mutex_);
    id = next_id_++;
    pending_[id] = pending;
  }

  Json message = Json::object();
  message["jsonrpc"] = "2.0";
  message["id"] = id;
  message["method"] = method;
  if (!params.is_null()) {
    message["params"] = std::move(params);
  }
  try {
    write_line(message.dump());
  } catch (...) {
    std::lock_guard lock(pending_mutex_);
    pending_.erase(id);
    throw;
  }

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  std::unique_lock lock(pending_mutex_);
  while (!pending->done) {
    if (abort != nullptr && abort->load()) {
      lock.unlock();
      try {
        write_line(Json{{"jsonrpc", "2.0"},
                        {"method", "notifications/cancelled"},
                        {"params", Json{{"requestId", id}, {"reason", "aborted"}}}}
                       .dump());
      } catch (const std::exception&) {
      }
      lock.lock();
      pending_.erase(id);
      throw std::runtime_error("aborted");
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      pending_.erase(id);
      throw std::runtime_error("MCP 请求超时: " + method);
    }
    if (closed_.load()) {
      pending_.erase(id);
      throw std::runtime_error("MCP server 已关闭: " + name_);
    }
    pending_cv_.wait_for(lock, std::chrono::milliseconds(50));
  }
  pending_.erase(id);
  if (!pending->error.empty()) {
    throw std::runtime_error(pending->error);
  }
  return pending->result;
}

Json Client::http_request(const std::string& method, Json params, std::int64_t timeout_ms,
                          const std::atomic_bool* abort) {
  if (url_.empty()) {
    throw std::runtime_error("MCP HTTP server 未配置 url: " + name_);
  }

  const std::int64_t id = next_id_++;
  Json message = Json::object();
  message["jsonrpc"] = "2.0";
  message["id"] = id;
  message["method"] = method;
  if (!params.is_null()) {
    message["params"] = std::move(params);
  }
  const std::string payload = message.dump();

  const auto build_headers = [this]() {
    std::vector<std::string> headers{
        "Content-Type: application/json",
        "Accept: application/json, text/event-stream",
    };
    if (!session_id_.empty()) {
      headers.push_back("Mcp-Session-Id: " + session_id_);
    }
    for (const auto& [key, value] : headers_) {
      headers.push_back(key + ": " + value);
    }
    return headers;
  };

  for (int attempt = 0;; ++attempt) {
    std::string body;
    bool too_large = false;
    const provider::HttpResponse response = provider::post_json_stream(
        url_, build_headers(), payload,
        [&body, &too_large](std::string_view bytes) {
          if (body.size() + bytes.size() > 32 * 1024 * 1024) {
            too_large = true;
            return;
          }
          body.append(bytes);
        },
        timeout_ms, abort);

    if (!response.ok()) {
      if (attempt < 2 && provider::is_retryable_response(response)) {
        if (!provider::sleep_with_cancel(provider::retry_delay_ms(response, attempt, 60'000),
                                         abort)) {
          throw std::runtime_error("aborted");
        }
        continue;
      }
      throw std::runtime_error(provider::describe_http_error(response));
    }
    if (too_large) {
      throw std::runtime_error("MCP HTTP 响应过大: " + name_);
    }
    if (const std::string session = response.header("mcp-session-id"); !session.empty()) {
      session_id_ = session;
    }

    const std::string content_type = response.header("content-type");
    const bool is_sse = content_type.find("text/event-stream") != std::string::npos;

    Json result = Json(nullptr);
    bool found = false;

    if (is_sse) {
      pi::sse::Parser parser;
      parser.feed(body, [&](pi::sse::Event&& event) {
        if (event.data.empty() || event.data == "[DONE]") {
          return;
        }
        Json incoming;
        try {
          incoming = Json::parse(event.data);
        } catch (const std::exception&) {
          return;
        }
        if (!incoming.is_object() || !incoming.contains("id") ||
            !incoming["id"].is_number_integer() || incoming["id"].get<std::int64_t>() != id) {
          return;
        }
        if (incoming.contains("error")) {
          const auto error = incoming["error"];
          throw std::runtime_error(error.is_object() ? error.value("message", error.dump())
                                                     : error.dump());
        }
        if (incoming.contains("result")) {
          result = incoming["result"];
          found = true;
        }
      });
    } else if (!body.empty()) {
      Json incoming;
      try {
        incoming = Json::parse(body);
      } catch (const std::exception& e) {
        throw std::runtime_error("MCP HTTP 响应不是合法 JSON: " + std::string{e.what()});
      }
      auto consume = [&](const Json& incoming_message) {
        if (!incoming_message.is_object() || !incoming_message.contains("id") ||
            !incoming_message["id"].is_number_integer() ||
            incoming_message["id"].get<std::int64_t>() != id) {
          return;
        }
        if (incoming_message.contains("error")) {
          const auto error = incoming_message["error"];
          throw std::runtime_error(error.is_object() ? error.value("message", error.dump())
                                                     : error.dump());
        }
        if (incoming_message.contains("result")) {
          result = incoming_message["result"];
          found = true;
        }
      };
      if (incoming.is_array()) {
        for (const auto& item : incoming) {
          consume(item);
        }
      } else {
        consume(incoming);
      }
    }

    if (!found) {
      throw std::runtime_error("MCP HTTP 响应缺少匹配的 result: " + method);
    }
    return result;
  }
}

void Client::http_notification(const std::string& method, Json params) {
  if (url_.empty()) {
    return;
  }
  Json message = Json::object();
  message["jsonrpc"] = "2.0";
  message["method"] = method;
  if (!params.is_null()) {
    message["params"] = std::move(params);
  }

  std::vector<std::string> headers{
      "Content-Type: application/json",
      "Accept: application/json, text/event-stream",
  };
  if (!session_id_.empty()) {
    headers.push_back("Mcp-Session-Id: " + session_id_);
  }
  for (const auto& [key, value] : headers_) {
    headers.push_back(key + ": " + value);
  }

  const provider::HttpResponse response = provider::post_json_stream(
      url_, headers, message.dump(), [](std::string_view) {}, kHandshakeTimeoutMs, nullptr);
  if (!response.ok()) {
    throw std::runtime_error(provider::describe_http_error(response));
  }
  if (const std::string session = response.header("mcp-session-id"); !session.empty()) {
    session_id_ = session;
  }
}

std::shared_ptr<Client> Client::start(const ServerConfig& config,
                                      std::vector<std::string>& warnings) {
  if (config.is_http()) {
    auto client = std::shared_ptr<Client>(new Client());
    client->name_ = config.name;
    client->http_ = true;
    client->url_ = config.url;
    client->headers_ = config.headers;
    try {
      Json params = Json::object();
      params["protocolVersion"] = "2024-11-05";
      params["capabilities"] = Json::object();
      params["clientInfo"] = Json{{"name", "pi_cpp"}, {"version", "0.1.0"}};
      (void)client->http_request("initialize", std::move(params), kHandshakeTimeoutMs, nullptr);
      client->http_notification("notifications/initialized", nullptr);
      return client;
    } catch (const std::exception& e) {
      warnings.push_back("mcp: HTTP 启动失败 " + config.name + ": " + e.what());
      return nullptr;
    }
  }

  int input_pipe[2];
  int output_pipe[2];
  if (::pipe(input_pipe) != 0 || ::pipe(output_pipe) != 0) {
    warnings.push_back("mcp: 创建管道失败: " + config.name);
    return nullptr;
  }

  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(input_pipe[0]);
    ::close(input_pipe[1]);
    ::close(output_pipe[0]);
    ::close(output_pipe[1]);
    warnings.push_back("mcp: fork 失败: " + config.name);
    return nullptr;
  }

  if (pid == 0) {
    ::setsid();
    ::dup2(input_pipe[0], STDIN_FILENO);
    ::dup2(output_pipe[1], STDOUT_FILENO);
    ::close(input_pipe[0]);
    ::close(input_pipe[1]);
    ::close(output_pipe[0]);
    ::close(output_pipe[1]);
    for (const auto& [key, value] : config.env) {
      ::setenv(key.c_str(), value.c_str(), 1);
    }
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(config.command.c_str()));
    for (const auto& arg : config.args) {
      argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);
    ::execvp(config.command.c_str(), argv.data());
    _exit(127);
  }

  ::close(input_pipe[0]);
  ::close(output_pipe[1]);

  auto client = std::shared_ptr<Client>(new Client());
  client->name_ = config.name;
  client->pid_ = pid;
  client->to_child_ = input_pipe[1];
  client->from_child_ = output_pipe[0];
  client->reader_ = std::thread([weak = std::weak_ptr<Client>(client)] {
    if (auto self = weak.lock()) {
      self->reader_loop();
    }
  });

  try {
    Json params = Json::object();
    params["protocolVersion"] = "2024-11-05";
    params["capabilities"] = Json::object();
    params["clientInfo"] = Json{{"name", "pi_cpp"}, {"version", "0.1.0"}};
    (void)client->request("initialize", std::move(params), kHandshakeTimeoutMs, nullptr);
    client->write_line(Json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}.dump());
    return client;
  } catch (const std::exception& e) {
    warnings.push_back("mcp: 启动失败 " + config.name + ": " + e.what());
    client->stop();
    return nullptr;
  }
}

std::vector<Json> Client::list_tools() {
  std::vector<Json> tools;
  std::string cursor;
  while (true) {
    Json params = Json::object();
    if (!cursor.empty()) {
      params["cursor"] = cursor;
    }
    const Json result = request("tools/list", std::move(params), kHandshakeTimeoutMs, nullptr);
    if (const auto list = result.find("tools"); list != result.end() && list->is_array()) {
      for (const auto& tool : *list) {
        tools.push_back(tool);
      }
    }
    const std::string next = result.value("nextCursor", "");
    if (next.empty() || next == cursor) {
      break;
    }
    cursor = next;
  }
  return tools;
}

CallResult Client::call_tool(const std::string& name, const Json& arguments,
                             const std::atomic_bool* abort) {
  const Json result = request(
      "tools/call",
      Json{{"name", name}, {"arguments", arguments.is_object() ? arguments : Json::object()}},
      kToolCallTimeoutMs, abort);

  CallResult call;
  call.is_error = result.value("isError", false);
  const auto content = result.find("content");
  if (content == result.end() || !content->is_array()) {
    return call;
  }
  for (const auto& block : *content) {
    if (!block.is_object()) {
      continue;
    }
    const std::string type = block.value("type", "");
    if (type == "text") {
      if (!call.text.empty()) {
        call.text.push_back('\n');
      }
      call.text += block.value("text", "");
    } else if (type == "image") {
      if (!call.text.empty()) {
        call.text.push_back('\n');
      }
      call.text += "[image: " + block.value("mimeType", std::string{"unknown"}) + "]";
    } else if (type == "resource") {
      const auto resource = block.find("resource");
      if (resource != block.end() && resource->is_object()) {
        if (!call.text.empty()) {
          call.text.push_back('\n');
        }
        call.text += resource->value("text", resource->value("uri", std::string{"[resource]"}));
      }
    }
  }
  return call;
}

void Client::stop() {
  closed_.store(true);
  if (to_child_ >= 0) {
    ::close(to_child_);
    to_child_ = -1;
  }
  if (pid_ > 0) {
    bool exited = false;
    for (int i = 0; i < 100; ++i) {
      int status = 0;
      const pid_t waited = ::waitpid(pid_, &status, WNOHANG);
      if (waited == pid_ || (waited < 0 && errno == ECHILD)) {
        exited = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!exited) {
      ::kill(-pid_, SIGKILL);
      ::kill(pid_, SIGKILL);
      int status = 0;
      ::waitpid(pid_, &status, 0);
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
  pending_cv_.notify_all();
}

class McpTool final : public agent::Tool {
public:
  McpTool(std::shared_ptr<Client> client, std::string exposed_name, std::string remote_name,
          std::string description, Json parameters)
      : client_(std::move(client)), exposed_name_(std::move(exposed_name)),
        remote_name_(std::move(remote_name)), description_(std::move(description)),
        parameters_(std::move(parameters)) {}

  [[nodiscard]] std::string_view name() const noexcept override { return exposed_name_; }
  [[nodiscard]] std::string_view description() const noexcept override { return description_; }
  [[nodiscard]] agent::Json parameters() const override { return parameters_; }

  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override {
    try {
      const CallResult result = client_->call_tool(remote_name_, arguments, context.abort);
      return agent::ToolResult{result.text, result.is_error, agent::Json::object()};
    } catch (const std::exception& e) {
      return agent::ToolResult{std::string{"MCP 调用失败: "} + e.what(), true,
                               agent::Json::object()};
    }
  }

private:
  std::shared_ptr<Client> client_;
  std::string exposed_name_;
  std::string remote_name_;
  std::string description_;
  Json parameters_;
};

Manager::~Manager() {
  stop();
}

std::shared_ptr<Manager> Manager::start(const std::filesystem::path& agent_dir,
                                        const std::filesystem::path& cwd, bool enabled,
                                        std::vector<std::string>& warnings) {
  auto manager = std::shared_ptr<Manager>(new Manager());
  if (!enabled) {
    return manager;
  }

  const std::vector<ServerConfig> configs = load_configs(agent_dir, cwd, warnings);
  std::unordered_map<std::string, bool> used_names;
  for (const auto& config : configs) {
    auto client = Client::start(config, warnings);
    if (!client) {
      continue;
    }
    manager->clients_.push_back(client);

    std::vector<Json> tools;
    try {
      tools = client->list_tools();
    } catch (const std::exception& e) {
      warnings.push_back("mcp: 列出工具失败 " + config.name + ": " + e.what());
      continue;
    }

    for (const auto& tool : tools) {
      if (!tool.is_object()) {
        continue;
      }
      const std::string remote = tool.value("name", "");
      if (remote.empty()) {
        continue;
      }
      const std::string exposed = mcp_tool_name(config.name, remote);
      if (used_names.contains(exposed)) {
        warnings.push_back("mcp: 工具名冲突，跳过 " + exposed);
        continue;
      }
      used_names[exposed] = true;
      Json parameters = Json::parse(R"({"type":"object","properties":{}})");
      if (const auto schema = tool.find("inputSchema");
          schema != tool.end() && schema->is_object()) {
        parameters = *schema;
      }
      const std::string description =
          tool.value("description", "MCP tool " + remote + " from " + config.name);
      manager->tools_.push_back(
          std::make_shared<McpTool>(client, exposed, remote, description, std::move(parameters)));
    }
  }
  return manager;
}

void Manager::stop() {
  for (auto& client : clients_) {
    if (client) {
      client->stop();
    }
  }
  clients_.clear();
  tools_.clear();
}

} // namespace pi::mcp
