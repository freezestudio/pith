#pragma once

// CLI `@file` 参数：文本展开为 <file>，图片转为 image attachment。

#include "base/error.hpp"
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

// 失败时返回 Error；空文件跳过。
[[nodiscard]] Result<FileArgsResult> expand_file_args(const std::vector<std::string>& files,
                                                      const std::filesystem::path& cwd);

} // namespace pi::config
