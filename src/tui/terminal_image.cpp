#include "tui/terminal_image.hpp"

#include <algorithm>
#include <cstdlib>

namespace pi::tui {

namespace {

bool contains(std::string_view text, std::string_view needle) {
  return text.find(needle) != std::string_view::npos;
}

const char* env(const char* name) {
  const char* value = std::getenv(name);
  return value == nullptr || *value == '\0' ? nullptr : value;
}

} // namespace

ImageProtocol detect_image_protocol() {
  if (const char* disabled = env("PITH_INLINE_IMAGES");
      disabled != nullptr && std::string_view{disabled} == "0") {
    return ImageProtocol::None;
  }
  if (const char* term = env("TERM");
      term != nullptr && (contains(term, "kitty") || contains(term, "ghostty"))) {
    return ImageProtocol::Kitty;
  }
  if (env("KITTY_WINDOW_ID") != nullptr) {
    return ImageProtocol::Kitty;
  }
  if (const char* program = env("TERM_PROGRAM");
      program != nullptr && contains(program, "iTerm")) {
    return ImageProtocol::Iterm2;
  }
  if (const char* lc = env("LC_TERMINAL"); lc != nullptr && contains(lc, "iTerm")) {
    return ImageProtocol::Iterm2;
  }
  if (const char* program = env("TERM_PROGRAM");
      program != nullptr && contains(program, "WezTerm")) {
    return ImageProtocol::Iterm2;
  }
  return ImageProtocol::None;
}

std::string inline_image_sequence(ImageProtocol protocol, std::string_view mime,
                                  std::string_view base64, std::size_t width_cells) {
  if (base64.empty() || protocol == ImageProtocol::None) {
    return {};
  }
  width_cells = std::clamp<std::size_t>(width_cells, 1, 200);
  if (protocol == ImageProtocol::Kitty) {
    // Kitty graphics 当前只支持 PNG 直传；其它格式交给 iTerm2 或跳过。
    if (mime != "image/png") {
      return {};
    }
    constexpr std::size_t kChunk = 4096;
    std::string out;
    for (std::size_t offset = 0; offset < base64.size(); offset += kChunk) {
      const std::size_t length = std::min(kChunk, base64.size() - offset);
      const bool last = offset + length >= base64.size();
      out += "\x1b_Gf=100,a=T,c=" + std::to_string(width_cells) +
             ",m=" + (last ? "0" : "1") + ";" + std::string{base64.substr(offset, length)} +
             "\x1b\\";
    }
    return out;
  }
  return "\x1b]1337;File=inline=1;width=" + std::to_string(width_cells) +
         ";height=auto;preserveAspectRatio=1:" + std::string{base64} + "\a";
}

std::string kitty_transmit_sequence(std::string_view base64, int image_id) {
  if (base64.empty() || image_id <= 0) {
    return {};
  }
  constexpr std::size_t kChunk = 4096;
  std::string out;
  for (std::size_t offset = 0; offset < base64.size(); offset += kChunk) {
    const std::size_t length = std::min(kChunk, base64.size() - offset);
    const bool last = offset + length >= base64.size();
    out += "\x1b_Ga=t,f=100,i=" + std::to_string(image_id) +
           ",m=" + (last ? "0" : "1") + ";" + std::string{base64.substr(offset, length)} +
           "\x1b\\";
  }
  return out;
}

std::string kitty_place_sequence(int image_id, std::size_t width_cells,
                                 std::size_t height_cells) {
  if (image_id <= 0) {
    return {};
  }
  width_cells = std::clamp<std::size_t>(width_cells, 1, 200);
  height_cells = std::clamp<std::size_t>(height_cells, 1, 200);
  return "\x1b_Ga=p,i=" + std::to_string(image_id) + ",p=" + std::to_string(image_id) +
         ",c=" + std::to_string(width_cells) + ",r=" + std::to_string(height_cells) + "\x1b\\";
}

std::string kitty_delete_all_sequence() {
  return "\x1b_Ga=d,d=A\x1b\\";
}

} // namespace pi::tui
