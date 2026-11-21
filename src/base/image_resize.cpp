#include "base/image_resize.hpp"

#include "base/base64.hpp"

#include <algorithm>
#include <cmath>
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include <vector>

#if PITH_HAS_IMAGE_CODECS
#include <jpeglib.h>
#include <png.h>
#endif

namespace pi::base {

namespace {

// 统一的 4 通道位图（RGBA）；JPEG 解码时 alpha 固定 255。
struct Bitmap {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> pixels;

  [[nodiscard]] bool valid() const {
    return width > 0 && height > 0 &&
           pixels.size() == static_cast<std::size_t>(width) * height * 4;
  }
};

#if PITH_HAS_IMAGE_CODECS

std::int64_t base64_size(std::size_t bytes) {
  return static_cast<std::int64_t>((bytes + 2) / 3 * 4);
}

struct JpegError {
  jpeg_error_mgr pub;
  jmp_buf jump;
};

void jpeg_error_exit(j_common_ptr info) {
  auto* error = reinterpret_cast<JpegError*>(info->err);
  longjmp(error->jump, 1);
}

bool decode_jpeg(std::string_view bytes, Bitmap& out) {
  jpeg_decompress_struct info{};
  JpegError error{};
  info.err = jpeg_std_error(&error.pub);
  error.pub.error_exit = jpeg_error_exit;
  if (setjmp(error.jump) != 0) {
    jpeg_destroy_decompress(&info);
    return false;
  }
  jpeg_create_decompress(&info);
  jpeg_mem_src(&info, reinterpret_cast<const unsigned char*>(bytes.data()),
               static_cast<unsigned long>(bytes.size()));
  if (jpeg_read_header(&info, TRUE) != JPEG_HEADER_OK) {
    jpeg_destroy_decompress(&info);
    return false;
  }
  info.out_color_space = JCS_RGB;
  jpeg_start_decompress(&info);
  out.width = static_cast<int>(info.output_width);
  out.height = static_cast<int>(info.output_height);
  out.pixels.assign(static_cast<std::size_t>(out.width) * out.height * 4, 255);
  std::vector<std::uint8_t> row(static_cast<std::size_t>(out.width) * 3);
  while (info.output_scanline < info.output_height) {
    JSAMPROW target = row.data();
    if (jpeg_read_scanlines(&info, &target, 1) == 0) {
      break;
    }
    const std::size_t y = info.output_scanline - 1;
    for (int x = 0; x < out.width; ++x) {
      std::uint8_t* pixel = &out.pixels[(y * out.width + x) * 4];
      pixel[0] = row[static_cast<std::size_t>(x) * 3];
      pixel[1] = row[static_cast<std::size_t>(x) * 3 + 1];
      pixel[2] = row[static_cast<std::size_t>(x) * 3 + 2];
      pixel[3] = 255;
    }
  }
  jpeg_finish_decompress(&info);
  jpeg_destroy_decompress(&info);
  return out.valid();
}

bool decode_png(std::string_view bytes, Bitmap& out) {
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  if (png_image_begin_read_from_memory(&image, bytes.data(), bytes.size()) == 0) {
    return false;
  }
  image.format = PNG_FORMAT_RGBA;
  out.width = static_cast<int>(image.width);
  out.height = static_cast<int>(image.height);
  out.pixels.assign(PNG_IMAGE_SIZE(image), 0);
  if (png_image_finish_read(&image, nullptr, out.pixels.data(), 0, nullptr) == 0) {
    png_image_free(&image);
    return false;
  }
  png_image_free(&image);
  return out.valid();
}

bool encode_png(const Bitmap& bitmap, std::string& out) {
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  image.width = static_cast<png_uint_32>(bitmap.width);
  image.height = static_cast<png_uint_32>(bitmap.height);
  image.format = PNG_FORMAT_RGBA;
  png_alloc_size_t size = 0;
  if (png_image_write_to_memory(&image, nullptr, &size, 0, bitmap.pixels.data(), 0, nullptr) == 0) {
    return false;
  }
  out.resize(size);
  if (png_image_write_to_memory(&image, out.data(), &size, 0, bitmap.pixels.data(), 0, nullptr) ==
      0) {
    return false;
  }
  out.resize(size);
  return true;
}

bool encode_jpeg(const Bitmap& bitmap, int quality, std::string& out) {
  jpeg_compress_struct info{};
  JpegError error{};
  info.err = jpeg_std_error(&error.pub);
  error.pub.error_exit = jpeg_error_exit;
  unsigned char* buffer = nullptr;
  unsigned long size = 0;
  if (setjmp(error.jump) != 0) {
    jpeg_destroy_compress(&info);
    std::free(buffer);
    return false;
  }
  jpeg_create_compress(&info);
  jpeg_mem_dest(&info, &buffer, &size);
  info.image_width = static_cast<JDIMENSION>(bitmap.width);
  info.image_height = static_cast<JDIMENSION>(bitmap.height);
  info.input_components = 3;
  info.in_color_space = JCS_RGB;
  jpeg_set_defaults(&info);
  jpeg_set_quality(&info, quality, TRUE);
  jpeg_start_compress(&info, TRUE);
  std::vector<std::uint8_t> row(static_cast<std::size_t>(bitmap.width) * 3);
  while (info.next_scanline < info.image_height) {
    const std::size_t y = info.next_scanline;
    for (int x = 0; x < bitmap.width; ++x) {
      const std::uint8_t* pixel = &bitmap.pixels[(y * bitmap.width + x) * 4];
      // JPEG 不支持 alpha：按白底合成，避免透明区域变黑。
      const int alpha = pixel[3];
      for (int c = 0; c < 3; ++c) {
        row[static_cast<std::size_t>(x) * 3 + c] =
            static_cast<std::uint8_t>((pixel[c] * alpha + 255 * (255 - alpha) + 127) / 255);
      }
    }
    JSAMPROW target = row.data();
    jpeg_write_scanlines(&info, &target, 1);
  }
  jpeg_finish_compress(&info);
  out.assign(reinterpret_cast<char*>(buffer), size);
  jpeg_destroy_compress(&info);
  std::free(buffer);
  return true;
}

#endif // PITH_HAS_IMAGE_CODECS

#if PITH_HAS_IMAGE_CODECS

// 区域平均缩小（目标尺寸不超过源图时）。alpha 不预乘，足够用于截图/照片。
Bitmap resize_box(const Bitmap& source, int target_width, int target_height) {
  Bitmap target;
  target.width = target_width;
  target.height = target_height;
  target.pixels.assign(static_cast<std::size_t>(target_width) * target_height * 4, 0);
  for (int y = 0; y < target_height; ++y) {
    const int y0 = static_cast<int>(static_cast<std::int64_t>(y) * source.height / target_height);
    const int y1 = std::min(
        source.height,
        std::max(y0 + 1,
                 static_cast<int>(static_cast<std::int64_t>(y + 1) * source.height /
                                  target_height)));
    for (int x = 0; x < target_width; ++x) {
      const int x0 =
          static_cast<int>(static_cast<std::int64_t>(x) * source.width / target_width);
      const int x1 = std::min(
          source.width,
          std::max(x0 + 1,
                   static_cast<int>(static_cast<std::int64_t>(x + 1) * source.width /
                                    target_width)));
      std::uint64_t sums[4] = {0, 0, 0, 0};
      for (int sy = y0; sy < y1; ++sy) {
        const std::uint8_t* row = &source.pixels[(static_cast<std::size_t>(sy) * source.width) * 4];
        for (int sx = x0; sx < x1; ++sx) {
          const std::uint8_t* pixel = row + static_cast<std::size_t>(sx) * 4;
          for (int c = 0; c < 4; ++c) {
            sums[c] += pixel[c];
          }
        }
      }
      const std::uint32_t count =
          static_cast<std::uint32_t>((y1 - y0) * (x1 - x0));
      std::uint8_t* pixel = &target.pixels[(static_cast<std::size_t>(y) * target_width + x) * 4];
      for (int c = 0; c < 4; ++c) {
        pixel[c] = static_cast<std::uint8_t>((sums[c] + count / 2) / count);
      }
    }
  }
  return target;
}

#endif // PITH_HAS_IMAGE_CODECS

} // namespace

bool image_resize_supported() {
#if PITH_HAS_IMAGE_CODECS
  return true;
#else
  return false;
#endif
}

std::optional<ResizedImage> resize_image(std::string_view bytes, std::string_view mime,
                                         const ImageResizeLimits& limits) {
#if PITH_HAS_IMAGE_CODECS
  if (!limits.active() || bytes.empty()) {
    return std::nullopt;
  }
  Bitmap source;
  if (mime == "image/png") {
    if (!decode_png(bytes, source)) {
      return std::nullopt;
    }
  } else if (mime == "image/jpeg") {
    if (!decode_jpeg(bytes, source)) {
      return std::nullopt;
    }
  } else {
    // GIF/WebP 等不在本轮范围内，保留原图。
    return std::nullopt;
  }
  if (!source.valid()) {
    return std::nullopt;
  }
  if (source.width <= limits.max_width && source.height <= limits.max_height &&
      base64_size(bytes.size()) < limits.max_bytes) {
    return std::nullopt;
  }

  std::int64_t target_width = source.width;
  std::int64_t target_height = source.height;
  if (target_width > limits.max_width) {
    target_height = std::max<std::int64_t>(
        1, static_cast<std::int64_t>(std::llround(
               static_cast<double>(target_height) * limits.max_width / target_width)));
    target_width = limits.max_width;
  }
  if (target_height > limits.max_height) {
    target_width = std::max<std::int64_t>(
        1, static_cast<std::int64_t>(std::llround(
               static_cast<double>(target_width) * limits.max_height / target_height)));
    target_height = limits.max_height;
  }

  std::vector<int> qualities{limits.jpeg_quality, 85, 70, 55, 40};
  std::sort(qualities.begin(), qualities.end(), std::greater<>());
  qualities.erase(std::unique(qualities.begin(), qualities.end()), qualities.end());

  int current_width = static_cast<int>(target_width);
  int current_height = static_cast<int>(target_height);
  while (true) {
    const Bitmap scaled = resize_box(source, current_width, current_height);
    std::string encoded;
    if (encode_png(scaled, encoded) && base64_size(encoded.size()) < limits.max_bytes) {
      return ResizedImage{"image/png", base64_encode(encoded), current_width, current_height};
    }
    for (int quality : qualities) {
      encoded.clear();
      if (encode_jpeg(scaled, quality, encoded) &&
          base64_size(encoded.size()) < limits.max_bytes) {
        return ResizedImage{"image/jpeg", base64_encode(encoded), current_width, current_height};
      }
    }
    if (current_width == 1 && current_height == 1) {
      break;
    }
    const int next_width =
        current_width == 1 ? 1 : std::max(1, static_cast<int>(current_width * 0.75));
    const int next_height =
        current_height == 1 ? 1 : std::max(1, static_cast<int>(current_height * 0.75));
    if (next_width == current_width && next_height == current_height) {
      break;
    }
    current_width = next_width;
    current_height = next_height;
  }
  return std::nullopt;
#else
  (void)bytes;
  (void)mime;
  (void)limits;
  return std::nullopt;
#endif
}

} // namespace pi::base
