#include "tui/clipboard.hpp"

#include "base/image.hpp"
#include "platform/clipboard.hpp"

namespace pi::tui {

Result<std::string> read_clipboard_text() { return platform::read_clipboard_text(); }

Result<ClipboardImage> read_clipboard_image() {
  auto bytes = platform::read_clipboard_image_bytes();
  if (!bytes) {
    return fail(bytes.error().message);
  }
  auto mime = pi::base::detect_image_mime_bytes(*bytes);
  if (!mime) {
    return fail("剪贴板内容不是支持的图片格式");
  }
  return ClipboardImage{*mime, std::move(*bytes)};
}

Result<void> copy_to_clipboard(std::string_view text) {
  return platform::write_clipboard_text(text);
}

} // namespace pi::tui
