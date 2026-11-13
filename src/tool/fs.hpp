#pragma once

// 文件类工具共用的小工具：路径解析与文本读取。

#include <filesystem>
#include <string>
#include <string_view>

namespace pi::tool {

// 支持 "~/"、绝对路径与相对 cwd 的路径。
[[nodiscard]] std::filesystem::path resolve_path(std::string_view raw,
                                                 const std::filesystem::path& cwd);

// 读取整个文件；失败时返回空串并填充 error。
[[nodiscard]] std::string read_text_file(const std::filesystem::path& path, std::string& error);

} // namespace pi::tool
