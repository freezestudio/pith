#pragma once

// CLI 参数解析。纯字符串处理，不依赖第三方库。

#include "config/options.hpp"

#include <string>
#include <string_view>

namespace pi::cli {

using config::Options;

struct ParseResult {
  Options options;
  std::string error;
};

[[nodiscard]] ParseResult parse_args(int argc, char** argv);

// 是否是 `pith` 的子命令名（auth/mcp/migrate/plugin/doctor/sign/verify/sandbox/update）。
[[nodiscard]] bool is_subcommand(std::string_view command);

// 检查“全局选项出现在子命令之前”的误用：子命令前只允许 --agent-dir/--cwd。
// 返回空字符串表示没有发现问题；否则返回可直接打印给用户的错误信息。
// 显式 -p/--print/--help/--version 等按普通 CLI 解析，不参与子命令检测。
[[nodiscard]] std::string check_subcommand_prefix(int argc, char** argv);

[[nodiscard]] std::string help_text();

} // namespace pi::cli
