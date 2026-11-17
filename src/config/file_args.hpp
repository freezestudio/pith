#pragma once

// CLI `@file` 参数：文本展开为 <file>，图片转为 image attachment。

#include "base/image.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pi::config {

struct FileArgsResult {
  std::string text;
  std::vector<base::ImageAttachment> images;
};

// 失败时返回 nullopt 并写入 error；空文件跳过。
[[nodiscard]] std::optional<FileArgsResult> expand_file_args(const std::vector<std::string>& files,
                                                             const std::filesystem::path& cwd,
                                                             std::string& error);

} // namespace pi::config
