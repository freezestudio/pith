#pragma once

// CLI `@file` 参数：把文件内容展开成 <file name="...">...</file> 文本。

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pi::cli {

// 失败时返回 nullopt 并写入 error；空文件跳过。
[[nodiscard]] std::optional<std::string> expand_file_args(const std::vector<std::string>& files,
                                                          const std::filesystem::path& cwd,
                                                          std::string& error);

} // namespace pi::cli
