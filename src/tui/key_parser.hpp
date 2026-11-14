#pragma once

// 原始 stdin 字节流 → 按键。支持 ANSI CSI 方向键/Home/End/Delete、
// bracketed paste 与 UTF-8；未完成的序列留到下一次 feed。

#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

struct Key {
  enum class Kind {
    Char,
    Enter,
    Backspace,
    Delete,
    Left,
    Right,
    Up,
    Down,
    Home,
    End,
    CtrlA,
    CtrlB,
    CtrlC,
    CtrlD,
    CtrlE,
    CtrlF,
    CtrlK,
    CtrlN,
    CtrlP,
    CtrlU,
    CtrlW,
    PageUp,
    PageDown,
    Escape,
    Tab,
    Unknown,
  };

  Kind kind = Kind::Unknown;
  // Char 的文本（一个码点，或粘贴的整段文本）。
  std::string text;
};

class KeyParser {
public:
  [[nodiscard]] std::vector<Key> feed(std::string_view bytes);

private:
  std::string pending_;
};

} // namespace pi::tui
