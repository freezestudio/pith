#pragma once

// 图片附件：MIME 探测、base64 编码与大小限制。

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace pi::base {

struct ImageAttachment {
  std::string mime;
  std::string base64;
  std::size_t bytes = 0;
};

[[nodiscard]] std::string base64_encode(std::string_view data);

// 按扩展名或文件头探测；支持 png/jpeg/gif/webp。
[[nodiscard]] std::optional<std::string> detect_image_mime(const std::filesystem::path& path);

// 按文件头探测（用于剪贴板等无路径数据）。
[[nodiscard]] std::optional<std::string> detect_image_mime_bytes(std::string_view bytes);

// 读取图片并编码；失败时写 error。默认上限 8 MiB。
[[nodiscard]] std::optional<ImageAttachment>
read_image_file(const std::filesystem::path& path, std::string& error,
                std::size_t max_bytes = 8 * 1024 * 1024);

} // namespace pi::base
