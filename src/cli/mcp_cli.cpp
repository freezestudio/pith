#include "cli/mcp_cli.hpp"
#include "base/fs.hpp"

#include "config/paths.hpp"
#include "mcp/client.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <system_error>

namespace pi::cli {

using namespace pi::config;

namespace {

using Json = provider::Json;

const char* kUsage = "用法:\n"
                     "  pith mcp list [--json] [--tools]\n"
                     "  pith mcp tools [server] [--json]\n"
                     "  pith mcp resources [server]\n"
                     "  pith mcp call <server> <tool> [json-args]\n"
                     "  pith mcp add <server> -- <command> [args...]\n"
                     "  pith mcp add <server> --url <url> [--header K=V]\n"
                     "  pith mcp remove <server>\n"
                     "\n"
                     "选项:\n"
                     "  -l, --local              使用 ./.pith/mcp.json（默认 ~/.pith/mcp.json）\n"
                     "  --env K=V                环境变量（可重复）\n"
                     "  --header K=V             HTTP 请求头（可重复）\n"
                     "  --command <cmd>          stdio 命令（等价于 -- <cmd>）\n"
                     "  --arg <value>            命令参数（可重复）\n";

bool take_value(int argc, char** argv, int& index, const char* name, std::string& out) {
  if (index + 1 >= argc) {
    std::cerr << "pith: " << name << " 缺少参数\n";
    return false;
  }
  out = argv[++index];
  return true;
}

bool parse_pair(const std::string& text, std::pair<std::string, std::string>& out) {
  const std::size_t equal = text.find('=');
  if (equal == std::string::npos || equal == 0) {
    return false;
  }
  out.first = text.substr(0, equal);
  out.second = text.substr(equal + 1);
  return true;
}

std::filesystem::path config_path(bool local) {
  if (local) {
    return std::filesystem::current_path() / ".pith" / "mcp.json";
  }
  return config::default_agent_dir() / "mcp.json";
}

Result<Json> read_root(const std::filesystem::path& path) {
  Json out = Json::object();
  out["mcpServers"] = Json::object();
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return out;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return fail("无法读取 " + pi::fs::to_utf8(path));
  }
  try {
    out = Json::parse(in);
  } catch (const std::exception& e) {
    return fail(pi::fs::to_utf8(path) + ": JSON 解析失败: " + e.what());
  }
  if (!out.is_object()) {
    return fail(pi::fs::to_utf8(path) + ": 根节点必须是对象");
  }
  if (!out.contains("mcpServers") || !out["mcpServers"].is_object()) {
    out["mcpServers"] = Json::object();
  }
  return out;
}

Result<void> write_root(const std::filesystem::path& path, const Json& root) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) {
    return fail("无法创建目录 " + pi::fs::to_utf8(path.parent_path()) + ": " + ec.message());
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return fail("无法写入 " + pi::fs::to_utf8(path));
  }
  out << root.dump(2) << '\n';
  out.flush();
  if (!out) {
    return fail("写入失败: " + pi::fs::to_utf8(path));
  }
  std::filesystem::permissions(
      path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
      std::filesystem::perm_options::replace, ec);
  return {};
}

std::string transport_of(const mcp::ServerConfig& config) {
  return config.is_http() ? "http" : "stdio";
}

Result<Json> tools_json(const mcp::ServerConfig& config) {
  std::vector<std::string> warnings;
  auto client = mcp::Client::start(config, warnings);
  if (!client) {
    return fail("无法启动");
  }
  Json tools = Json::array();
  try {
    tools = client->list_tools();
  } catch (const std::exception& e) {
    client->stop();
    return fail(e.what());
  }
  client->stop();
  return tools;
}

void print_warnings(const std::vector<std::string>& warnings) {
  for (const auto& warning : warnings) {
    std::cerr << "pith: " << warning << '\n';
  }
}

int run_list(int argc, char** argv) {
  bool json = false;
  bool with_tools = false;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--json") {
      json = true;
    } else if (arg == "--tools") {
      with_tools = true;
    } else {
      std::cerr << "pith: 未知参数: " << arg << '\n';
      return 2;
    }
  }

  std::vector<std::string> warnings;
  const auto configs = mcp::load_all_configs(
      config::default_agent_dir(), std::filesystem::current_path() / ".pith", warnings, true);
  print_warnings(warnings);

  Json out = Json::array();
  bool failed = false;
  for (const auto& config : configs) {
    Json item = Json::object();
    item["name"] = config.name;
    item["transport"] = transport_of(config);
    item["enabled"] = config.enabled;
    item["source"] = config.source;
    if (!config.command.empty()) {
      item["command"] = config.command;
      item["args"] = config.args;
    }
    if (!config.url.empty()) {
      item["url"] = config.url;
    }

    if (with_tools && config.enabled) {
      auto tools = tools_json(config);
      if (!tools) {
        failed = true;
        item["error"] = tools.error().message;
      } else {
        Json names = Json::array();
        for (const auto& tool : *tools) {
          if (tool.is_object() && tool.contains("name") && tool["name"].is_string()) {
            names.push_back(tool["name"]);
          }
        }
        item["tools"] = std::move(names);
      }
    }
    out.push_back(std::move(item));
  }

  if (json) {
    std::cout << out.dump(2) << '\n';
    return failed ? 1 : 0;
  }

  for (const auto& item : out) {
    std::cout << item.value("name", "") << '\t' << item.value("transport", "") << '\t'
              << (item.value("enabled", false) ? "enabled" : "disabled") << '\t'
              << item.value("source", "") << '\n';
    if (item.contains("error")) {
      std::cout << "  error: " << item.value("error", "") << '\n';
    } else if (item.contains("tools")) {
      std::cout << "  tools: " << item["tools"].size();
      if (!item["tools"].empty()) {
        std::cout << " (";
        bool first = true;
        for (const auto& name : item["tools"]) {
          if (!first) {
            std::cout << ", ";
          }
          first = false;
          std::cout << name.get<std::string>();
        }
        std::cout << ')';
      }
      std::cout << '\n';
    }
  }
  if (configs.empty()) {
    std::cout << "(没有配置 MCP server)\n";
  }
  return failed ? 1 : 0;
}

int run_tools(int argc, char** argv) {
  std::string server;
  bool json = false;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--json") {
      json = true;
    } else if (server.empty() && (arg.empty() || arg.front() != '-')) {
      server = arg;
    } else {
      std::cerr << "pith: 未知参数: " << arg << '\n';
      return 2;
    }
  }

  std::vector<std::string> warnings;
  const auto configs = mcp::load_configs(config::default_agent_dir(),
                                         std::filesystem::current_path() / ".pith", warnings, true);
  print_warnings(warnings);

  Json out = Json::object();
  int failures = 0;
  bool matched = false;
  for (const auto& config : configs) {
    if (!server.empty() && config.name != server) {
      continue;
    }
    matched = true;
    auto tools = tools_json(config);
    if (!tools) {
      std::cerr << "pith: " << config.name << ": " << tools.error().message << '\n';
      ++failures;
      continue;
    }
    if (json) {
      out[config.name] = *tools;
    } else {
      for (const auto& tool : *tools) {
        if (!tool.is_object()) {
          continue;
        }
        std::cout << config.name << '\t' << tool.value("name", "") << '\t'
                  << tool.value("description", "") << '\n';
      }
    }
  }
  if (!server.empty() && !matched) {
    std::cerr << "pith: 没有 server: " << server << '\n';
    return 1;
  }
  if (json) {
    std::cout << out.dump(2) << '\n';
  }
  return failures == 0 ? 0 : 1;
}

int run_resources(int argc, char** argv) {
  std::string server;
  if (argc > 2) {
    server = argv[2];
  }
  if (argc > 3) {
    std::cerr << "pith: 参数过多\n";
    return 2;
  }

  std::vector<std::string> warnings;
  const auto configs = mcp::load_configs(config::default_agent_dir(),
                                         std::filesystem::current_path() / ".pith", warnings, true);
  print_warnings(warnings);
  int failures = 0;
  for (const auto& config : configs) {
    if (!server.empty() && config.name != server) {
      continue;
    }
    std::vector<std::string> client_warnings;
    auto client = mcp::Client::start(config, client_warnings);
    print_warnings(client_warnings);
    if (!client) {
      ++failures;
      continue;
    }
    try {
      if (!client->resources_capable()) {
        std::cerr << "pith: " << config.name << ": 不支持 resources\n";
        ++failures;
      } else {
        const Json resources = client->list_resources("", nullptr);
        const auto list = resources.find("resources");
        if (list != resources.end() && list->is_array()) {
          for (const auto& item : *list) {
            std::cout << config.name << "\tresource\t" << item.value("uri", "") << '\t'
                      << item.value("name", "") << '\n';
          }
        }
        const Json templates = client->list_resource_templates("", nullptr);
        const auto template_list = templates.find("resourceTemplates");
        if (template_list != templates.end() && template_list->is_array()) {
          for (const auto& item : *template_list) {
            std::cout << config.name << "\ttemplate\t" << item.value("uriTemplate", "") << '\t'
                      << item.value("name", "") << '\n';
          }
        }
      }
    } catch (const std::exception& e) {
      std::cerr << "pith: " << config.name << ": " << e.what() << '\n';
      ++failures;
    }
    client->stop();
  }
  return failures == 0 ? 0 : 1;
}

int run_call(int argc, char** argv) {
  if (argc < 4) {
    std::cerr << "pith: 用法: pith mcp call <server> <tool> [json-args]\n";
    return 2;
  }
  const std::string server = argv[2];
  const std::string tool = argv[3];
  Json arguments = Json::object();
  if (argc >= 5) {
    try {
      arguments = Json::parse(argv[4]);
    } catch (const std::exception& e) {
      std::cerr << "pith: 参数不是合法 JSON: " << e.what() << '\n';
      return 2;
    }
    if (!arguments.is_object()) {
      std::cerr << "pith: 参数必须是 JSON 对象\n";
      return 2;
    }
  }

  std::vector<std::string> warnings;
  const auto configs = mcp::load_configs(config::default_agent_dir(),
                                         std::filesystem::current_path() / ".pith", warnings, true);
  print_warnings(warnings);
  for (const auto& config : configs) {
    if (config.name != server) {
      continue;
    }
    std::vector<std::string> client_warnings;
    auto client = mcp::Client::start(config, client_warnings);
    print_warnings(client_warnings);
    if (!client) {
      std::cerr << "pith: 无法启动 server: " << server << '\n';
      return 1;
    }
    try {
      const auto result = client->call_tool(tool, arguments, nullptr);
      std::cout << result.text;
      if (!result.text.empty() && result.text.back() != '\n') {
        std::cout << '\n';
      }
      client->stop();
      return result.is_error ? 1 : 0;
    } catch (const std::exception& e) {
      std::cerr << "pith: " << e.what() << '\n';
      client->stop();
      return 1;
    }
  }
  std::cerr << "pith: 没有 server: " << server << '\n';
  return 1;
}

int run_add(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << kUsage;
    return 2;
  }
  const std::string name = argv[2];
  if (name.empty() || name.front() == '-') {
    std::cerr << "pith: 非法 server 名: " << name << '\n';
    return 2;
  }
  bool local = false;
  McpServerDraft draft;
  for (int i = 3; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--") {
      if (i + 1 < argc && draft.command.empty()) {
        draft.command = argv[i + 1];
        for (int j = i + 2; j < argc; ++j) {
          draft.args.emplace_back(argv[j]);
        }
      } else {
        for (int j = i + 1; j < argc; ++j) {
          draft.args.emplace_back(argv[j]);
        }
      }
      break;
    }
    if (arg == "-l" || arg == "--local") {
      local = true;
      continue;
    }
    std::string value;
    if (arg == "--url") {
      if (!take_value(argc, argv, i, "--url", draft.url)) {
        return 2;
      }
    } else if (arg == "--command") {
      if (!take_value(argc, argv, i, "--command", draft.command)) {
        return 2;
      }
    } else if (arg == "--arg") {
      if (!take_value(argc, argv, i, "--arg", value)) {
        return 2;
      }
      draft.args.push_back(value);
    } else if (arg == "--env" || arg == "--header") {
      if (!take_value(argc, argv, i, arg.c_str(), value)) {
        return 2;
      }
      std::pair<std::string, std::string> pair;
      if (!parse_pair(value, pair)) {
        std::cerr << "pith: " << arg << " 需要 K=V: " << value << '\n';
        return 2;
      }
      (arg == "--env" ? draft.env : draft.headers).push_back(std::move(pair));
    } else if (draft.command.empty()) {
      // 兼容 `pith mcp add name command args...`：首个非选项作为命令。
      draft.command = arg;
    } else {
      draft.args.push_back(arg);
    }
  }

  if (draft.command.empty() && draft.url.empty()) {
    std::cerr << "pith: 需要 -- <command> 或 --url\n";
    return 2;
  }
  if (!draft.command.empty() && !draft.url.empty()) {
    std::cerr << "pith: command 与 url 不能同时指定\n";
    return 2;
  }

  const auto path = config_path(local);
  auto root_result = read_root(path);
  if (!root_result) {
    std::cerr << "pith: " << root_result.error().message << '\n';
    return 1;
  }
  Json root = std::move(*root_result);
  root = upsert_mcp_server(std::move(root), name, draft);
  const auto written = write_root(path, root);
  if (!written) {
    std::cerr << "pith: " << written.error().message << '\n';
    return 1;
  }
  std::cout << "saved " << name << " to " << pi::fs::to_utf8(path) << '\n';
  return 0;
}

int run_remove(int argc, char** argv) {
  bool local = false;
  std::string name;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-l" || arg == "--local") {
      local = true;
    } else if (name.empty()) {
      name = arg;
    } else {
      std::cerr << "pith: 参数过多\n";
      return 2;
    }
  }
  if (name.empty()) {
    std::cerr << "pith: 用法: pith mcp remove <server> [-l]\n";
    return 2;
  }

  const auto path = config_path(local);
  auto root_result = read_root(path);
  if (!root_result) {
    std::cerr << "pith: " << root_result.error().message << '\n';
    return 1;
  }
  Json root = std::move(*root_result);
  if (!erase_mcp_server(root, name)) {
    std::cerr << "pith: 没有 server: " << name << '\n';
    return 1;
  }
  const auto written = write_root(path, root);
  if (!written) {
    std::cerr << "pith: " << written.error().message << '\n';
    return 1;
  }
  std::cout << "removed " << name << '\n';
  return 0;
}

} // namespace

Json upsert_mcp_server(Json root, const std::string& name, const McpServerDraft& draft) {
  if (!root.is_object()) {
    root = Json::object();
  }
  if (!root.contains("mcpServers") || !root["mcpServers"].is_object()) {
    root["mcpServers"] = Json::object();
  }
  Json& servers = root["mcpServers"];
  Json entry = servers.contains(name) && servers[name].is_object() ? servers[name] : Json::object();
  entry.erase("command");
  entry.erase("args");
  entry.erase("url");
  entry.erase("env");
  entry.erase("headers");
  if (!draft.command.empty()) {
    entry["command"] = draft.command;
    if (!draft.args.empty()) {
      entry["args"] = draft.args;
    }
  }
  if (!draft.url.empty()) {
    entry["url"] = draft.url;
  }
  if (!draft.env.empty()) {
    Json env = Json::object();
    for (const auto& [key, value] : draft.env) {
      env[key] = value;
    }
    entry["env"] = std::move(env);
  }
  if (!draft.headers.empty()) {
    Json headers = Json::object();
    for (const auto& [key, value] : draft.headers) {
      headers[key] = value;
    }
    entry["headers"] = std::move(headers);
  }
  servers[name] = std::move(entry);
  return root;
}

bool erase_mcp_server(Json& root, const std::string& name) {
  if (!root.is_object() || !root.contains("mcpServers") || !root["mcpServers"].is_object()) {
    return false;
  }
  return root["mcpServers"].erase(name) > 0;
}

int run_mcp_command(int argc, char** argv) {
  if (argc < 2 || std::string_view{argv[1]} == "--help" || std::string_view{argv[1]} == "-h") {
    std::cout << kUsage;
    return argc < 2 ? 2 : 0;
  }
  const std::string command = argv[1];
  // 与 plugin/auth 一致：嵌套子命令的 --help/-h 返回用法。
  for (int i = 2; i < argc; ++i) {
    const std::string_view arg{argv[i]};
    if (arg == "--help" || arg == "-h") {
      std::cout << kUsage;
      return 0;
    }
  }
  if (command == "list") {
    return run_list(argc, argv);
  }
  if (command == "tools") {
    return run_tools(argc, argv);
  }
  if (command == "resources") {
    return run_resources(argc, argv);
  }
  if (command == "call") {
    return run_call(argc, argv);
  }
  if (command == "add") {
    return run_add(argc, argv);
  }
  if (command == "remove") {
    return run_remove(argc, argv);
  }
  std::cerr << "pith: 未知 mcp 子命令: " << command << '\n' << kUsage;
  return 2;
}

} // namespace pi::cli
