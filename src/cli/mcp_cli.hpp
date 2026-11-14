#pragma once

// `pith mcp` 子命令：查看/修改 mcp.json，调试 tools/resources。

#include "provider/types.hpp"

#include <string>
#include <utility>
#include <vector>

namespace pi::cli {

struct McpServerDraft {
  std::string command;
  std::vector<std::string> args;
  std::string url;
  std::vector<std::pair<std::string, std::string>> env;
  std::vector<std::pair<std::string, std::string>> headers;
};

// 在 mcp.json 根对象中新增/替换 server，保留其他字段。
[[nodiscard]] provider::Json upsert_mcp_server(provider::Json root, const std::string& name,
                                               const McpServerDraft& draft);

// 删除 server；不存在返回 false。
[[nodiscard]] bool erase_mcp_server(provider::Json& root, const std::string& name);

// argv[0] == "mcp"。
int run_mcp_command(int argc, char** argv);

} // namespace pi::cli
