#pragma once

// 图片缩放：models.json 的 inputLimits.images.resize。
//
// 与 pi 的 image-resize-worker 对齐：
// - 宽高都超限时先按最大宽高等比缩放；
// - 依次尝试 PNG 与 JPEG（jpegQuality/85/70/55/40），取能满足 maxBytes 的编码；
// - maxBytes 指 base64 编码后的长度；
// - 仍超限则按 0.75 逐级缩小，直到 1x1。
//
// 编解码依赖 libpng + libjpeg（构建时可选）。缺失时 resize_image 返回
// nullopt，调用方保留原图。

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pi::base {

struct ImageResizeLimits {
  std::int64_t max_width = 0;
  std::int64_t max_height = 0;
  // base64 编码后的最大字节数。
  std::int64_t max_bytes = 0;
  int jpeg_quality = 80;

  [[nodiscard]] bool active() const {
    return max_width > 0 && max_height > 0 && max_bytes > 0;
  }
};

struct ResizedImage {
  std::string mime;
  std::string base64;
  int width = 0;
  int height = 0;
};

// 构建时是否启用了图片缩放（libpng + libjpeg）。
[[nodiscard]] bool image_resize_supported();

// 需要缩小时返回新图；原图已满足限制、格式不支持或解码失败时返回 nullopt。
[[nodiscard]] std::optional<ResizedImage>
resize_image(std::string_view bytes, std::string_view mime, const ImageResizeLimits& limits);

} // namespace pi::base
