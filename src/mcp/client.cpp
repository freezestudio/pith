#include "mcp/client.hpp"
#include "base/json.hpp"

#include "base/child_process.hpp"
#include "provider/http.hpp"
#include "provider/retry.hpp"
#include "base/sse.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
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

constexpr std::size_t kMaxModelOutputBytes = 20 * 1024;
constexpr std::size_t kMaxBufferedLineBytes = 16 * 1024 * 1024;

// MCP over HTTP 默认只允许 https；本地 loopback 放行 http，方便本地 server。
// 私网 http 可显式设 PITH_ALLOW_INSECURE_MCP_HTTP=1 放行（配置里的 headers
// 往往带 bearer token，明文传输会泄露）。
Result<void> validate_http_url(std::string_view url) {
  const auto scheme_end = url.find("://");
  if (scheme_end == std::string_view::npos) {
    return fail("MCP HTTP url 缺少 scheme: " + std::string{url});
  }
  std::string scheme{url.substr(0, scheme_end)};
  std::transform(scheme.begin(), scheme.end(), scheme.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (scheme != "http" && scheme != "https") {
    return fail("MCP HTTP url 只支持 http/https: " + std::string{url});
  }
  if (scheme == "https") {
    return {};
  }
  const char* override = std::getenv("PITH_ALLOW_INSECURE_MCP_HTTP");
  if (override != nullptr && *override != '\0') {
    return {};
  }

  std::string_view rest = url.substr(scheme_end + 3);
  const auto authority_end = rest.find_first_of("/?#");
  const std::string_view authority = rest.substr(0, authority_end);
  std::string host;
  if (!authority.empty() && authority.front() == '[') {
    const auto close = authority.find(']');
    host = close == std::string_view::npos ? std::string{authority}
                                           : std::string{authority.substr(1, close - 1)};
  } else {
    const auto colon = authority.rfind(':');
    host = std::string{authority.substr(0, colon)};
  }
  std::transform(host.begin(), host.end(), host.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  // 只认严格的 127.0.0.0/8 字面量，避免 "127.evil.com" 这类域名被误判。
  const bool ipv4_loopback =
      host.starts_with("127.") &&
      std::all_of(host.begin() + 4, host.end(), [](char c) {
        return std::isdigit(static_cast<unsigned char>(c)) != 0 || c == '.';
      });
  const bool loopback = host == "localhost" || host == "::1" || host == "[::1]" || ipv4_loopback;
  if (!loopback) {
    return fail("MCP HTTP url 必须使用 https（仅 loopback 允许 http）: " + std::string{url});
  }
  return {};
}

// JSON-RPC 允许 id 为数字或字符串；服务端可能把数字 id 回显成 "1"。
std::optional<std::int64_t> json_request_id(const Json& object) {
  const auto it = object.find("id");
  if (it == object.end()) {
    return std::nullopt;
  }
  if (it->is_number_integer()) {
    return it->get<std::int64_t>();
  }
  if (it->is_string()) {
    const auto& text = it->get_ref<const std::string&>();
    std::int64_t value = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec == std::errc() && ptr == text.data() + text.size()) {
      return value;
    }
  }
  return std::nullopt;
}

std::string sanitize_tool_segment(std::string_view value) {
  std::string out;
  out.reserve(value.size());
  for (const char c : value) {
    const bool ascii_alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9');
    if (ascii_alnum || c == '_' || c == '-' || c == '.') {
      out.push_back(c);
    } else {
      out.push_back('_');
    }
  }
  return out.empty() ? std::string{"tool"} : out;
}

std::uint64_t fnv1a(std::string_view text) {
  std::uint64_t hash = 1469598103934665603ULL;
  for (const char c : text) {
    hash ^= static_cast<unsigned char>(c);
    hash *= 1099511628211ULL;
  }
  return hash;
}

std::string middle_truncate(std::string_view text, std::size_t max_bytes, bool& truncated) {
  if (text.size() <= max_bytes) {
    truncated = false;
    return std::string{text};
  }
  truncated = true;
  const std::size_t head = max_bytes / 2;
  const std::size_t tail = max_bytes - head;
  std::size_t head_end = head;
  while (head_end < text.size() &&
         (static_cast<unsigned char>(text[head_end]) & 0xC0) == 0x80) {
    ++head_end;
  }
  std::size_t tail_start = text.size() - tail;
  while (tail_start < text.size() &&
         (static_cast<unsigned char>(text[tail_start]) & 0xC0) == 0x80) {
    ++tail_start;
  }
  std::string out{text.substr(0, head_end)};
  out += "\n\n... [MCP 输出过长，中间部分已截断] ...\n\n";
  out += text.substr(tail_start);
  return out;
}

std::filesystem::path write_full_output(std::string_view text) {
  static std::atomic<std::uint64_t> counter{0};
  const auto name = "pith-mcp-" + std::to_string(::getpid()) + "-" +
                    std::to_string(counter.fetch_add(1, std::memory_order_relaxed)) + ".txt";
  const std::filesystem::path path = std::filesystem::temp_directory_path() / name;
  std::ofstream out(path, std::ios::binary);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  return path;
}

std::string prompt_text(const Json& content) {
  if (content.is_string()) {
    return content.get<std::string>();
  }
  if (content.is_object()) {
    const std::string type = content.value("type", "");
    if (type == "text") {
      return content.value("text", "");
    }
    if (type == "image") {
      return "[image " + content.value("mimeType", std::string{"unknown"}) + "]";
    }
    if (type == "audio") {
      return "[audio " + content.value("mimeType", std::string{"unknown"}) + "]";
    }
    if (type == "resource") {
      const auto resource = content.find("resource");
      if (resource != content.end() && resource->is_object()) {
        return resource->value("text", resource->value("uri", std::string{"[resource]"}));
      }
      return "[resource]";
    }
    return content.value("text", content.value("uri", ""));
  }
  if (content.is_array()) {
    std::string out;
    for (const auto& block : content) {
      const std::string text = prompt_text(block);
      if (text.empty()) {
        continue;
      }
      if (!out.empty()) {
        out.push_back('\n');
      }
      out += text;
    }
    return out;
  }
  return {};
}

std::string xml_escape(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    switch (c) {
    case '&':
      out += "&amp;";
      break;
    case '<':
      out += "&lt;";
      break;
    case '>':
      out += "&gt;";
      break;
    case '"':
      out += "&quot;";
      break;
    default:
      out.push_back(c);
    }
  }
  return out;
}

std::string command_component(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    if (c == ' ' || c == '\t' || c == '/' || static_cast<unsigned char>(c) < 0x20) {
      out.push_back('_');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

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
    warnings.push_back(path.native() + ": JSON 解析失败: " + e.what());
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

} // namespace

std::string mcp_tool_name(std::string_view server, std::string_view tool) {
  std::string name = "mcp__" + sanitize_tool_segment(server) + "__" + sanitize_tool_segment(tool);
  if (name.size() > 64) {
    char suffix[10];
    std::snprintf(suffix, sizeof(suffix), "_%08x",
                  static_cast<unsigned>(fnv1a(name) & 0xFFFFFFFFu));
    name.resize(64 - 9);
    name += suffix;
  }
  return name;
}

CallResult convert_call_result(const Json& result) {
  CallResult call;
  call.is_error = result.value("isError", false);

  std::vector<std::string> text_segments;
  std::vector<Json> image_blocks;
  const auto content = result.find("content");
  if (content != result.end() && content->is_array()) {
    for (const auto& block : *content) {
      if (!block.is_object()) {
        continue;
      }
      const std::string type = block.value("type", "");
      if (type == "text") {
        const std::string text = block.value("text", "");
        if (!text.empty()) {
          text_segments.push_back(text);
        }
      } else if (type == "image") {
        const std::string data = block.value("data", "");
        const std::string mime = block.value("mimeType", "image/png");
        if (!data.empty()) {
          image_blocks.push_back(Json{{"type", "image"}, {"data", data}, {"mimeType", mime}});
          text_segments.push_back("[image: " + mime + "]");
        }
      } else if (type == "resource") {
        const auto resource = block.find("resource");
        if (resource != block.end() && resource->is_object()) {
          const std::string text = resource->value("text", "");
          if (!text.empty()) {
            text_segments.push_back(text);
          } else {
            text_segments.push_back(resource->value("uri", "[resource]"));
          }
        }
      } else if (type == "resource_link") {
        std::string label = block.value("name", block.value("uri", "[resource]"));
        const std::string uri = block.value("uri", "");
        if (!uri.empty() && uri != label) {
          label += " (" + uri + ")";
        }
        text_segments.push_back(label);
      } else if (type == "audio") {
        text_segments.push_back("[audio: " + block.value("mimeType", std::string{"unknown"}) + "]");
      }
    }
  }

  std::string full_text;
  for (const auto& segment : text_segments) {
    if (!full_text.empty()) {
      full_text.push_back('\n');
    }
    full_text += segment;
  }

  bool truncated = false;
  std::string visible = middle_truncate(full_text, kMaxModelOutputBytes, truncated);
  if (truncated) {
    const auto path = write_full_output(full_text);
    call.details["truncated"] = true;
    call.details["fullOutputPath"] = path.native();
    if (!visible.empty()) {
      visible += "\n\n";
    }
    visible += "完整输出已写入: " + path.native();
  }

  if (const auto structured = result.find("structuredContent");
      structured != result.end() && !structured->is_null()) {
    call.details["structuredContent"] = *structured;
    if (visible.empty()) {
      visible = dump_json(*structured);
    }
  }

  call.text = std::move(visible);
  if (!image_blocks.empty()) {
    call.content = std::move(image_blocks);
    if (!call.text.empty()) {
      call.content.insert(call.content.begin(), Json{{"type", "text"}, {"text", call.text}});
    }
  }
  return call;
}

std::vector<ServerConfig> load_all_configs(const std::filesystem::path& agent_dir,
                                           const std::filesystem::path& project_dir,
                                           std::vector<std::string>& warnings, bool load_project) {
  std::map<std::string, ServerConfig> merged;

  const auto load_into = [&](const std::filesystem::path& path, bool project) {
    std::vector<std::string> local_warnings;
    auto configs = load_file(path, local_warnings);
    warnings.insert(warnings.end(), local_warnings.begin(), local_warnings.end());
    for (auto& config : configs) {
      config.source = path.native();
      if (config.command.empty() && config.url.empty()) {
        // 项目条目可以只覆盖 enabled。
        if (project) {
          const auto existing = merged.find(config.name);
          if (existing != merged.end()) {
            existing->second.enabled = config.enabled;
          }
        }
        continue;
      }
      merged[config.name] = std::move(config);
    }
  };

  if (!agent_dir.empty()) {
    load_into(agent_dir / "mcp.json", false);
  }
  if (load_project && !project_dir.empty()) {
    load_into(project_dir / "mcp.json", true);
  }

  std::vector<ServerConfig> out;
  out.reserve(merged.size());
  for (auto& [name, config] : merged) {
    (void)name;
    out.push_back(std::move(config));
  }
  return out;
}

std::vector<ServerConfig> load_configs(const std::filesystem::path& agent_dir,
                                       const std::filesystem::path& project_dir,
                                       std::vector<std::string>& warnings, bool load_project) {
  std::vector<ServerConfig> all = load_all_configs(agent_dir, project_dir, warnings, load_project);
  std::vector<ServerConfig> out;
  out.reserve(all.size());
  for (auto& config : all) {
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
    // 恶意/故障 server 不换行会无限增长；超过上限直接断开（fail-closed）。
    if (buffer.size() > kMaxBufferedLineBytes &&
        buffer.find('\n') == std::string::npos) {
      break;
    }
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
      const auto request_id = json_request_id(message);
      if (!request_id) {
        continue; // notification
      }
      std::shared_ptr<Pending> pending;
      {
        std::lock_guard lock(pending_mutex_);
        const auto it = pending_.find(*request_id);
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
            error->is_object() ? error->value("message", dump_json(*error)) : dump_json(*error);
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
    write_line(dump_json(message));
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
        write_line(dump_json(Json{{"jsonrpc", "2.0"},
                                  {"method", "notifications/cancelled"},
                                  {"params", Json{{"requestId", id}, {"reason", "aborted"}}}}));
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

  const std::int64_t id = next_id_.fetch_add(1);
  Json message = Json::object();
  message["jsonrpc"] = "2.0";
  message["id"] = id;
  message["method"] = method;
  if (!params.is_null()) {
    message["params"] = std::move(params);
  }
  const std::string payload = dump_json(message);

  const auto build_headers = [this]() {
    std::vector<std::string> headers{
        "Content-Type: application/json",
        "Accept: application/json, text/event-stream",
    };
    std::string session;
    {
      std::lock_guard lock(session_mutex_);
      session = session_id_;
    }
    if (!session.empty()) {
      headers.push_back("Mcp-Session-Id: " + session);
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
      std::lock_guard lock(session_mutex_);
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
        if (!incoming.is_object() || json_request_id(incoming) != id) {
          return;
        }
        if (incoming.contains("error")) {
          const auto error = incoming["error"];
          throw std::runtime_error(error.is_object() ? error.value("message", dump_json(error))
                                                     : dump_json(error));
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
        if (!incoming_message.is_object() || json_request_id(incoming_message) != id) {
          return;
        }
        if (incoming_message.contains("error")) {
          const auto error = incoming_message["error"];
          throw std::runtime_error(error.is_object() ? error.value("message", dump_json(error))
                                                     : dump_json(error));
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
  std::string session;
  {
    std::lock_guard lock(session_mutex_);
    session = session_id_;
  }
  if (!session.empty()) {
    headers.push_back("Mcp-Session-Id: " + session);
  }
  for (const auto& [key, value] : headers_) {
    headers.push_back(key + ": " + value);
  }

  const provider::HttpResponse response = provider::post_json_stream(
      url_, headers, dump_json(message), [](std::string_view) {}, kHandshakeTimeoutMs, nullptr);
  if (!response.ok()) {
    throw std::runtime_error(provider::describe_http_error(response));
  }
  if (const std::string new_session = response.header("mcp-session-id"); !new_session.empty()) {
    std::lock_guard lock(session_mutex_);
    session_id_ = new_session;
  }
}

std::shared_ptr<Client> Client::start(const ServerConfig& config,
                                      std::vector<std::string>& warnings) {
  if (config.is_http()) {
    if (const auto valid = validate_http_url(config.url); !valid) {
      warnings.push_back("mcp: " + config.name + ": " + valid.error().message);
      return nullptr;
    }
    auto client = std::shared_ptr<Client>(new Client());
    client->name_ = config.name;
    client->http_ = true;
    client->url_ = config.url;
    client->headers_ = config.headers;
    try {
      Json params = Json::object();
      params["protocolVersion"] = "2024-11-05";
      params["capabilities"] = Json::object();
      params["clientInfo"] = Json{{"name", "pith"}, {"version", "0.1.0"}};
      const Json init =
          client->http_request("initialize", std::move(params), kHandshakeTimeoutMs, nullptr);
      if (const auto capabilities = init.find("capabilities");
          capabilities != init.end() && capabilities->is_object()) {
        client->resources_capable_ = capabilities->contains("resources");
        client->prompts_capable_ = capabilities->contains("prompts");
      }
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
    pi::child_process::close_inherited_fds();
    pi::child_process::scrub_sensitive_env();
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
    params["clientInfo"] = Json{{"name", "pith"}, {"version", "0.1.0"}};
    const Json init =
        client->request("initialize", std::move(params), kHandshakeTimeoutMs, nullptr);
    if (const auto capabilities = init.find("capabilities");
        capabilities != init.end() && capabilities->is_object()) {
      client->resources_capable_ = capabilities->contains("resources");
      client->prompts_capable_ = capabilities->contains("prompts");
    }
    client->write_line(dump_json(Json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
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

Json Client::list_prompts(const std::string& cursor, const std::atomic_bool* abort) {
  Json params = Json::object();
  if (!cursor.empty()) {
    params["cursor"] = cursor;
  }
  return request("prompts/list", std::move(params), kHandshakeTimeoutMs, abort);
}

Json Client::get_prompt(const std::string& name, const Json& arguments,
                        const std::atomic_bool* abort) {
  Json params = Json::object();
  params["name"] = name;
  if (arguments.is_object() && !arguments.empty()) {
    params["arguments"] = arguments;
  }
  return request("prompts/get", std::move(params), kHandshakeTimeoutMs, abort);
}

CallResult Client::call_tool(const std::string& name, const Json& arguments,
                             const std::atomic_bool* abort) {
  const Json result = request(
      "tools/call",
      Json{{"name", name}, {"arguments", arguments.is_object() ? arguments : Json::object()}},
      kToolCallTimeoutMs, abort);

  return convert_call_result(result);
}

Json Client::list_resources(const std::string& cursor, const std::atomic_bool* abort) {
  Json params = Json::object();
  if (!cursor.empty()) {
    params["cursor"] = cursor;
  }
  return request("resources/list", std::move(params), kHandshakeTimeoutMs, abort);
}

Json Client::list_resource_templates(const std::string& cursor, const std::atomic_bool* abort) {
  Json params = Json::object();
  if (!cursor.empty()) {
    params["cursor"] = cursor;
  }
  return request("resources/templates/list", std::move(params), kHandshakeTimeoutMs, abort);
}

Json Client::read_resource(const std::string& uri, const std::atomic_bool* abort) {
  return request("resources/read", Json{{"uri", uri}}, kToolCallTimeoutMs, abort);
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
          std::string namespace_name, std::string description, Json parameters)
      : client_(std::move(client)), exposed_name_(std::move(exposed_name)),
        remote_name_(std::move(remote_name)), namespace_name_(std::move(namespace_name)),
        description_(std::move(description)), parameters_(std::move(parameters)) {}

  [[nodiscard]] std::string_view name() const noexcept override { return exposed_name_; }
  [[nodiscard]] std::string_view description() const noexcept override { return description_; }
  [[nodiscard]] agent::Json parameters() const override { return parameters_; }
  // MCP 工具默认不声明；由 tool_search 按需加载，避免 server 一多就撑爆请求。
  [[nodiscard]] agent::ToolExposure exposure() const noexcept override {
    return agent::ToolExposure::Deferred;
  }
  [[nodiscard]] std::string_view namespace_name() const noexcept override {
    return namespace_name_;
  }

  agent::ToolResult execute(const agent::Json& arguments,
                            const agent::ToolContext& context) override {
    try {
      const CallResult result = client_->call_tool(remote_name_, arguments, context.abort);
      return agent::ToolResult{result.text, result.is_error, result.details, result.content};
    } catch (const std::exception& e) {
      return agent::ToolResult{std::string{"MCP 调用失败: "} + e.what(), true,
                               agent::Json::object()};
    }
  }

private:
  std::shared_ptr<Client> client_;
  std::string exposed_name_;
  std::string remote_name_;
  std::string namespace_name_;
  std::string description_;
  Json parameters_;
};

using ResourceClients = std::vector<std::pair<std::string, std::shared_ptr<Client>>>;

Json resource_list_result(const ResourceClients& clients, const std::string& server,
                          const std::string& cursor, const std::atomic_bool* abort,
                          const char* method) {
  Json resources = Json::array();
  std::string next_cursor;
  auto append = [&](const std::string& name, const Json& result) {
    const auto list = result.find(method);
    if (list == result.end() || !list->is_array()) {
      return;
    }
    for (const auto& item : *list) {
      Json copy = item;
      if (copy.is_object() && !copy.contains("server")) {
        copy["server"] = name;
      }
      resources.push_back(std::move(copy));
    }
    const std::string next = result.value("nextCursor", "");
    if (next_cursor.empty() && !next.empty()) {
      next_cursor = next;
    }
  };

  if (!server.empty()) {
    for (const auto& [name, client] : clients) {
      if (name != server) {
        continue;
      }
      const Json result = std::string_view{method} == "resources"
                              ? client->list_resources(cursor, abort)
                              : client->list_resource_templates(cursor, abort);
      append(name, result);
      break;
    }
  } else {
    for (const auto& [name, client] : clients) {
      const Json result = std::string_view{method} == "resources"
                              ? client->list_resources("", abort)
                              : client->list_resource_templates("", abort);
      append(name, result);
    }
  }

  const char* key = std::string_view{method} == "resources" ? "resources" : "resourceTemplates";
  Json out = Json::object();
  out[key] = std::move(resources);
  if (!next_cursor.empty()) {
    out["nextCursor"] = next_cursor;
  }
  return out;
}

class ListResourcesTool final : public agent::Tool {
public:
  explicit ListResourcesTool(ResourceClients clients) : clients_(std::move(clients)) {}

  [[nodiscard]] std::string_view name() const noexcept override { return "list_mcp_resources"; }
  [[nodiscard]] std::string_view description() const noexcept override {
    return "List MCP resources. Optionally filter by server and continue with cursor.";
  }
  [[nodiscard]] agent::Json parameters() const override {
    return Json::parse(
        R"({"type":"object","properties":{"server":{"type":"string"},"cursor":{"type":"string"}}})");
  }

  agent::ToolResult execute(const Json& arguments, const agent::ToolContext& context) override {
    try {
      const std::string server = arguments.value("server", "");
      const std::string cursor = arguments.value("cursor", "");
      return agent::ToolResult{
          resource_list_result(clients_, server, cursor, context.abort, "resources").dump(2), false,
          Json::object()};
    } catch (const std::exception& e) {
      return agent::ToolResult{std::string{"MCP resources/list 失败: "} + e.what(), true,
                               Json::object()};
    }
  }

private:
  ResourceClients clients_;
};

class ListResourceTemplatesTool final : public agent::Tool {
public:
  explicit ListResourceTemplatesTool(ResourceClients clients) : clients_(std::move(clients)) {}

  [[nodiscard]] std::string_view name() const noexcept override {
    return "list_mcp_resource_templates";
  }
  [[nodiscard]] std::string_view description() const noexcept override {
    return "List MCP resource URI templates.";
  }
  [[nodiscard]] agent::Json parameters() const override {
    return Json::parse(
        R"({"type":"object","properties":{"server":{"type":"string"},"cursor":{"type":"string"}}})");
  }

  agent::ToolResult execute(const Json& arguments, const agent::ToolContext& context) override {
    try {
      const std::string server = arguments.value("server", "");
      const std::string cursor = arguments.value("cursor", "");
      return agent::ToolResult{
          resource_list_result(clients_, server, cursor, context.abort, "resourceTemplates")
              .dump(2),
          false, Json::object()};
    } catch (const std::exception& e) {
      return agent::ToolResult{std::string{"MCP resources/templates/list 失败: "} + e.what(), true,
                               Json::object()};
    }
  }

private:
  ResourceClients clients_;
};

class ReadResourceTool final : public agent::Tool {
public:
  explicit ReadResourceTool(ResourceClients clients) : clients_(std::move(clients)) {}

  [[nodiscard]] std::string_view name() const noexcept override { return "read_mcp_resource"; }
  [[nodiscard]] std::string_view description() const noexcept override {
    return "Read one MCP resource by server and uri.";
  }
  [[nodiscard]] agent::Json parameters() const override {
    return Json::parse(
        R"({"type":"object","properties":{"server":{"type":"string"},"uri":{"type":"string"}},"required":["server","uri"]})");
  }

  agent::ToolResult execute(const Json& arguments, const agent::ToolContext& context) override {
    const std::string server = arguments.value("server", "");
    const std::string uri = arguments.value("uri", "");
    if (server.empty() || uri.empty()) {
      return agent::ToolResult{"缺少 server 或 uri", true, Json::object()};
    }
    for (const auto& [name, client] : clients_) {
      if (name != server) {
        continue;
      }
      try {
        const Json result = client->read_resource(uri, context.abort);
        std::string text;
        if (const auto contents = result.find("contents");
            contents != result.end() && contents->is_array()) {
          for (const auto& item : *contents) {
            if (!item.is_object()) {
              continue;
            }
            if (const auto value = item.find("text"); value != item.end() && value->is_string()) {
              if (!text.empty()) {
                text.push_back('\n');
              }
              text += value->get<std::string>();
            } else if (const auto blob = item.find("blob");
                       blob != item.end() && blob->is_string()) {
              if (!text.empty()) {
                text.push_back('\n');
              }
              text += "[binary resource: " + item.value("mimeType", std::string{"unknown"}) + ", " +
                      std::to_string(blob->get_ref<const std::string&>().size()) + " base64 chars]";
            }
          }
        }
        if (text.empty()) {
          text = result.dump(2);
        }
        return agent::ToolResult{std::move(text), false, Json::object()};
      } catch (const std::exception& e) {
        return agent::ToolResult{std::string{"MCP resources/read 失败: "} + e.what(), true,
                                 Json::object()};
      }
    }
    return agent::ToolResult{"未知 MCP server: " + server, true, Json::object()};
  }

private:
  ResourceClients clients_;
};

Manager::~Manager() {
  stop();
}

std::shared_ptr<Manager> Manager::start(const std::filesystem::path& agent_dir,
                                        const std::filesystem::path& project_dir, bool enabled,
                                        std::vector<std::string>& warnings, bool load_project) {
  auto manager = std::shared_ptr<Manager>(new Manager());
  if (!enabled) {
    return manager;
  }

  const std::vector<ServerConfig> configs =
      load_configs(agent_dir, project_dir, warnings, load_project);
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
      manager->tools_.push_back(std::make_shared<McpTool>(
          client, exposed, remote, "mcp__" + config.name, description, std::move(parameters)));
    }
  }

  ResourceClients resource_clients;
  for (const auto& client : manager->clients_) {
    if (client && client->resources_capable()) {
      resource_clients.emplace_back(client->name(), client);
    }
  }
  if (!resource_clients.empty()) {
    manager->tools_.push_back(std::make_shared<ListResourcesTool>(resource_clients));
    manager->tools_.push_back(std::make_shared<ListResourceTemplatesTool>(resource_clients));
    manager->tools_.push_back(std::make_shared<ReadResourceTool>(std::move(resource_clients)));
  }

  std::unordered_map<std::string, bool> used_prompts;
  for (const auto& client : manager->clients_) {
    if (!client || !client->prompts_capable()) {
      continue;
    }
    std::string cursor;
    try {
      while (true) {
        const Json result = client->list_prompts(cursor, nullptr);
        if (const auto list = result.find("prompts"); list != result.end() && list->is_array()) {
          for (const auto& item : *list) {
            if (!item.is_object()) {
              continue;
            }
            const std::string name = item.value("name", "");
            if (name.empty()) {
              continue;
            }
            PromptInfo prompt;
            prompt.server = client->name();
            prompt.name = name;
            prompt.description =
                item.value("description", "MCP prompt " + name + " from " + prompt.server);
            prompt.command =
                "mcp__" + command_component(prompt.server) + "__" + command_component(prompt.name);
            if (used_prompts.contains(prompt.command)) {
              warnings.push_back("mcp: prompt 命令冲突，跳过 /" + prompt.command);
              continue;
            }
            if (const auto arguments = item.find("arguments");
                arguments != item.end() && arguments->is_array()) {
              for (const auto& argument : *arguments) {
                if (!argument.is_object()) {
                  continue;
                }
                PromptArgument parsed;
                parsed.name = argument.value("name", "");
                if (parsed.name.empty()) {
                  continue;
                }
                parsed.description = argument.value("description", "");
                parsed.required = argument.value("required", false);
                prompt.arguments.push_back(std::move(parsed));
              }
            }
            used_prompts[prompt.command] = true;
            manager->prompts_.push_back(std::move(prompt));
          }
        }
        const std::string next = result.value("nextCursor", "");
        if (next.empty() || next == cursor) {
          break;
        }
        cursor = next;
      }
    } catch (const std::exception& e) {
      warnings.push_back("mcp: 列出 prompts 失败 " + client->name() + ": " + e.what());
    }
  }
  return manager;
}

Result<std::string> Manager::get_prompt(const std::string& server, const std::string& name,
                                        const Json& arguments, const std::atomic_bool* abort) {
  std::shared_ptr<Client> target;
  for (const auto& client : clients_) {
    if (client && client->name() == server) {
      target = client;
      break;
    }
  }
  if (!target) {
    return fail("未知 MCP server: " + server);
  }
  if (abort != nullptr && abort->load(std::memory_order_relaxed)) {
    return fail("已中止");
  }

  try {
    const Json result = target->get_prompt(name, arguments, abort);
    const auto messages = result.find("messages");
    if (messages == result.end() || !messages->is_array() || messages->empty()) {
      return fail("MCP prompt 没有返回消息");
    }

    std::string out =
        "<mcp_prompt server=\"" + xml_escape(server) + "\" name=\"" + xml_escape(name) + "\">\n";
    bool has_content = false;
    for (const auto& message : *messages) {
      if (!message.is_object()) {
        continue;
      }
      const std::string role = message.value("role", "user");
      const std::string text = prompt_text(message.value("content", Json::object()));
      if (text.empty()) {
        continue;
      }
      out += "[" + role + "]\n" + text + "\n";
      has_content = true;
    }
    if (!has_content) {
      return fail("MCP prompt 返回了空内容");
    }
    out += "</mcp_prompt>";
    return out;
  } catch (const std::exception& e) {
    if (abort != nullptr && abort->load(std::memory_order_relaxed)) {
      return fail("已中止");
    }
    return fail(std::string{"MCP prompts/get 失败: "} + e.what());
  }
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
