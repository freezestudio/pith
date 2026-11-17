#pragma once

// 终端内联图片：Kitty graphics protocol 与 iTerm2 inline images。
// 仅用于 regular 模式的消息回显；fullscreen 由行渲染器接管，不插入图片。

#include <cstddef>
#include <string>
#include <string_view>

namespace pi::tui {

enum class ImageProtocol { None, Kitty, Iterm2 };

// 根据环境变量判断终端是否支持内联图片。
[[nodiscard]] ImageProtocol detect_image_protocol();

// 生成内联图片序列；base64 为图片原始数据编码。width_cells 为显示列数。
[[nodiscard]] std::string inline_image_sequence(ImageProtocol protocol, std::string_view mime,
                                                std::string_view base64,
                                                std::size_t width_cells);

// fullscreen Kitty：先传输（a=t），再按 id 放置（a=p）；退出时删除全部。
[[nodiscard]] std::string kitty_transmit_sequence(std::string_view base64, int image_id);
[[nodiscard]] std::string kitty_place_sequence(int image_id, std::size_t width_cells,
                                               std::size_t height_cells);
[[nodiscard]] std::string kitty_delete_all_sequence();

} // namespace pi::tui
