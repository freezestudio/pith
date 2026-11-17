#pragma once

// 原始 stdin 字节流 → 按键。支持 ANSI CSI 方向键/Home/End/Delete、
// bracketed paste（保留原文换行）、SGR 鼠标（ESC[<b;x;yM/m）与 UTF-8；
// 未完成的序列留到下一次 feed。

#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

// SGR 鼠标事件；button 去掉修饰位后的原始值：0 左键、1 中键、2 右键、
// 64 滚轮上、65 滚轮下。
struct MouseEvent {
  int button = 0;
  int x = 0;
  int y = 0;
  bool pressed = false;
};

// 修饰键位（与终端 CSI-u / modifyOtherKeys 解耦）。
enum KeyModifier : unsigned {
  kModCtrl = 1u,
  kModAlt = 2u,
  kModShift = 4u,
  kModMeta = 8u,
};

struct Key {
  enum class Kind {
    Char,
    Enter,
    // ESC + CR/LF：Alt+Enter（也兼容部分终端的 Shift+Enter 映射）。
    AltEnter,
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
    Mouse,
    // bracketed paste：text 为完整原文（保留换行）。
    Paste,
    // 未单独列出的 Ctrl+字母（CtrlOther 时 ctrl 为 'a'..'z'）。
    CtrlOther,
    Unknown,
  };

  Kind kind = Kind::Unknown;
  // Char 的文本（一个码点，或粘贴的整段文本）。
  std::string text{};
  // CtrlOther 对应的字母。
  char ctrl = 0;
  // Mouse 事件（其余 Kind 忽略）。
  MouseEvent mouse{};
  // 修饰键位；CSI-u / modifyOtherKeys / 带修饰的 CSI 序列使用。
  unsigned modifiers = 0;
};

class KeyParser {
public:
  [[nodiscard]] std::vector<Key> feed(std::string_view bytes);
  // 单独的 ESC 需要等后续字节才能区分序列；主循环在短超时后调用 flush。
  [[nodiscard]] bool awaiting_escape() const noexcept;
  [[nodiscard]] std::vector<Key> flush_pending();

private:
  std::string pending_;
};

} // namespace pi::tui
