#include "agent/loop.hpp"
#include "base/base64.hpp"
#include "base/image.hpp"
#include "base/image_resize.hpp"
#include "session/store.hpp"
#include "tool_api/tool.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#if PITH_HAS_IMAGE_CODECS
#include <jpeglib.h>
#include <png.h>
#endif

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-image-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

#if PITH_HAS_IMAGE_CODECS

std::string make_png(int width, int height, bool alpha) {
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      std::uint8_t* pixel = &pixels[(static_cast<std::size_t>(y) * width + x) * 4];
      pixel[0] = static_cast<std::uint8_t>(x * 255 / std::max(1, width - 1));
      pixel[1] = static_cast<std::uint8_t>(y * 255 / std::max(1, height - 1));
      pixel[2] = static_cast<std::uint8_t>((x + y) % 256);
      pixel[3] = alpha ? 160 : 255;
    }
  }
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  image.width = static_cast<png_uint_32>(width);
  image.height = static_cast<png_uint_32>(height);
  image.format = PNG_FORMAT_RGBA;
  png_alloc_size_t size = 0;
  if (png_image_write_to_memory(&image, nullptr, &size, 0, pixels.data(), 0, nullptr) == 0) {
    return {};
  }
  std::string out(size, '\0');
  if (png_image_write_to_memory(&image, out.data(), &size, 0, pixels.data(), 0, nullptr) == 0) {
    return {};
  }
  out.resize(size);
  return out;
}

std::string make_jpeg(int width, int height) {
  jpeg_compress_struct info{};
  jpeg_error_mgr error{};
  info.err = jpeg_std_error(&error);
  jpeg_create_compress(&info);
  unsigned char* buffer = nullptr;
  unsigned long size = 0;
  jpeg_mem_dest(&info, &buffer, &size);
  info.image_width = static_cast<JDIMENSION>(width);
  info.image_height = static_cast<JDIMENSION>(height);
  info.input_components = 3;
  info.in_color_space = JCS_RGB;
  jpeg_set_defaults(&info);
  jpeg_set_quality(&info, 90, TRUE);
  jpeg_start_compress(&info, TRUE);
  std::vector<std::uint8_t> row(static_cast<std::size_t>(width) * 3);
  while (info.next_scanline < info.image_height) {
    for (int x = 0; x < width; ++x) {
      row[static_cast<std::size_t>(x) * 3] = static_cast<std::uint8_t>(x * 4);
      row[static_cast<std::size_t>(x) * 3 + 1] = static_cast<std::uint8_t>(info.next_scanline * 4);
      row[static_cast<std::size_t>(x) * 3 + 2] = 128;
    }
    JSAMPROW target = row.data();
    jpeg_write_scanlines(&info, &target, 1);
  }
  jpeg_finish_compress(&info);
  std::string out(reinterpret_cast<char*>(buffer), size);
  std::free(buffer);
  jpeg_destroy_compress(&info);
  return out;
}

int read_be32(const char* bytes) {
  return (static_cast<int>(static_cast<std::uint8_t>(bytes[0])) << 24) |
         (static_cast<int>(static_cast<std::uint8_t>(bytes[1])) << 16) |
         (static_cast<int>(static_cast<std::uint8_t>(bytes[2])) << 8) |
         static_cast<int>(static_cast<std::uint8_t>(bytes[3]));
}

int png_dimension(std::string_view bytes, bool height) {
  if (bytes.size() < 24 || bytes.substr(12, 4) != "IHDR") {
    return -1;
  }
  return read_be32(bytes.data() + (height ? 20 : 16));
}

int jpeg_dimension(std::string_view bytes, bool height) {
  std::size_t i = 2;
  while (i + 9 < bytes.size()) {
    if (static_cast<std::uint8_t>(bytes[i]) != 0xFF) {
      ++i;
      continue;
    }
    const std::uint8_t marker = static_cast<std::uint8_t>(bytes[i + 1]);
    if (marker == 0xD8 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7)) {
      i += 2;
      continue;
    }
    const int length = (static_cast<std::uint8_t>(bytes[i + 2]) << 8) |
                       static_cast<std::uint8_t>(bytes[i + 3]);
    if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
      const int h = (static_cast<std::uint8_t>(bytes[i + 5]) << 8) |
                    static_cast<std::uint8_t>(bytes[i + 6]);
      const int w = (static_cast<std::uint8_t>(bytes[i + 7]) << 8) |
                    static_cast<std::uint8_t>(bytes[i + 8]);
      return height ? h : w;
    }
    i += 2 + static_cast<std::size_t>(length);
  }
  return -1;
}

#endif // PITH_HAS_IMAGE_CODECS

class MockProvider final : public pi::provider::Provider {
public:
  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }

  pi::provider::ChatResult chat(const pi::provider::ChatRequest& request,
                                const pi::provider::EventCallback& on_event,
                                const std::atomic_bool*) override {
    requests.push_back(request);
    pi::provider::ChatResult result;
    result.text = "ok";
    result.stop_reason = "stop";
    result.model = "mock";
    result.provider = "mock";
    result.api = "openai-completions";
    if (on_event) {
      pi::provider::StreamEvent event;
      event.kind = pi::provider::StreamEvent::Kind::TextDelta;
      event.text = "ok";
      on_event(event);
      pi::provider::StreamEvent stop;
      stop.kind = pi::provider::StreamEvent::Kind::Stop;
      stop.stop_reason = "stop";
      on_event(stop);
    }
    return result;
  }

  std::vector<pi::provider::ChatRequest> requests;
};

void test_support_flag() {
#if PITH_HAS_IMAGE_CODECS
  check(pi::base::image_resize_supported(), "image: 编解码可用");
#else
  check(!pi::base::image_resize_supported(), "image: 编解码不可用");
  const auto result =
      pi::base::resize_image("x", "image/png", pi::base::ImageResizeLimits{16, 16, 1024, 80});
  check(!result.has_value(), "image: 无编解码时返回 nullopt");
#endif
}

void test_png_resize() {
#if PITH_HAS_IMAGE_CODECS
  const std::string png = make_png(64, 32, false);
  check(!png.empty(), "image: 生成 PNG");
  const pi::base::ImageResizeLimits limits{16, 16, 4 * 1024 * 1024, 80};
  const auto resized = pi::base::resize_image(png, "image/png", limits);
  check(resized.has_value(), "image: PNG 缩放");
  if (!resized) {
    return;
  }
  check(resized->mime == "image/png", "image: PNG 优先保留无损");
  const auto bytes = pi::base::base64_decode(resized->base64);
  check(bytes.has_value(), "image: 结果 base64");
  if (bytes) {
    check(png_dimension(*bytes, false) == 16 && png_dimension(*bytes, true) == 8,
          "image: PNG 尺寸 16x8");
    check(pi::base::detect_image_mime_bytes(*bytes) == "image/png", "image: PNG MIME");
  }

  const pi::base::ImageResizeLimits loose{2000, 2000, 4 * 1024 * 1024, 80};
  check(!pi::base::resize_image(png, "image/png", loose).has_value(),
        "image: 已满足限制时不重编码");

  check(!pi::base::resize_image(png, "image/gif", limits).has_value(),
        "image: 不支持 GIF");
#endif
}

void test_max_bytes() {
#if PITH_HAS_IMAGE_CODECS
  const std::string png = make_png(96, 96, true);
  const pi::base::ImageResizeLimits limits{96, 96, 400, 80};
  const auto resized = pi::base::resize_image(png, "image/png", limits);
  check(resized.has_value(), "image: maxBytes 触发缩放");
  if (!resized) {
    return;
  }
  check(static_cast<std::int64_t>(resized->base64.size()) < limits.max_bytes,
        "image: 结果小于 maxBytes");
  check(resized->width < 96 || resized->height < 96, "image: 尺寸逐级缩小");
#endif
}

void test_jpeg_resize() {
#if PITH_HAS_IMAGE_CODECS
  const std::string jpeg = make_jpeg(40, 20);
  const pi::base::ImageResizeLimits limits{10, 10, 4 * 1024 * 1024, 80};
  const auto resized = pi::base::resize_image(jpeg, "image/jpeg", limits);
  check(resized.has_value(), "image: JPEG 缩放");
  if (!resized) {
    return;
  }
  const auto bytes = pi::base::base64_decode(resized->base64);
  check(bytes.has_value(), "image: JPEG 结果 base64");
  if (bytes) {
    if (resized->mime == "image/jpeg") {
      check(jpeg_dimension(*bytes, false) == 10 && jpeg_dimension(*bytes, true) == 5,
            "image: JPEG 尺寸 10x5");
    }
  }
#endif
}

void test_request_resize() {
#if PITH_HAS_IMAGE_CODECS
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "session.jsonl", "/tmp");
  pi::agent::ToolRegistry tools;
  MockProvider provider;

  pi::agent::AgentOptions options;
  options.system = "system";
  options.provider = "mock";
  options.model = "mock";
  options.supports_images = true;
  options.image_resize = pi::base::ImageResizeLimits{16, 16, 4 * 1024 * 1024, 80};
  pi::agent::AgentLoop loop(provider, session, tools, options);

  const std::string png = make_png(64, 32, false);
  const pi::provider::Json image{{"type", "image"},
                                 {"mimeType", "image/png"},
                                 {"data", pi::base::base64_encode(png)},
                                 {"bytes", png.size()}};
  const auto result = loop.run("看图", {}, {image});
  check(result.completed, "image: agent 完成");
  check(provider.requests.size() == 1, "image: 一次请求");
  if (provider.requests.size() == 1) {
    const auto& messages = provider.requests[0].messages;
    check(!messages.empty(), "image: 请求消息");
    if (!messages.empty()) {
      const auto& content = messages[0]["content"];
      check(content.is_array() && content.size() == 2, "image: user 消息含图片");
      if (content.is_array() && content.size() == 2) {
        const auto& block = content[1];
        check(block.value("mimeType", "") == "image/png", "image: 请求内 MIME");
        const auto bytes = pi::base::base64_decode(block.value("data", ""));
        check(bytes.has_value(), "image: 请求内 base64");
        if (bytes) {
          check(bytes->size() < png.size(), "image: 请求内图片变小");
          check(png_dimension(*bytes, false) == 16 && png_dimension(*bytes, true) == 8,
                "image: 请求内尺寸");
        }
      }
    }
  }
  // 会话保留原图，便于回放/导出。
  bool session_original = false;
  for (const auto* entry : session.active_branch()) {
    if (!entry->is_message() || entry->message().role() != "user") {
      continue;
    }
    const auto content = entry->message().raw().find("content");
    if (content == entry->message().raw().end() || !content->is_array()) {
      continue;
    }
    for (const auto& block : *content) {
      if (block.value("type", "") == "image") {
        session_original = block.value("data", "") == pi::base::base64_encode(png);
      }
    }
  }
  check(session_original, "image: 会话保留原图");
#endif
}

} // namespace

int main() {
  test_support_flag();
  test_png_resize();
  test_max_bytes();
  test_jpeg_resize();
  test_request_resize();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("image: all checks passed");
  return 0;
}
