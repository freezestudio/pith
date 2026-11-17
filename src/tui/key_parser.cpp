#include "tui/key_parser.hpp"

#include <algorithm>
#include <cstddef>
#include <string>

namespace pi::tui {

namespace {

using Kind = Key::Kind;

// UTF-8 起始字节期望的总长度；非法返回 0。
std::size_t utf8_sequence_length(unsigned char lead) {
  if (lead < 0x80) {
    return 1;
  }
  if ((lead & 0xE0) == 0xC0) {
    return 2;
  }
  if ((lead & 0xF0) == 0xE0) {
    return 3;
  }
  if ((lead & 0xF8) == 0xF0) {
    return 4;
  }
  return 0;
}

Kind control_key(unsigned char byte) {
  switch (byte) {
  case 0x01:
    return Kind::CtrlA;
  case 0x02:
    return Kind::CtrlB;
  case 0x03:
    return Kind::CtrlC;
  case 0x04:
    return Kind::CtrlD;
  case 0x05:
    return Kind::CtrlE;
  case 0x06:
    return Kind::CtrlF;
  case 0x0B:
    return Kind::CtrlK;
  case 0x0E:
    return Kind::CtrlN;
  case 0x10:
    return Kind::CtrlP;
  case 0x15:
    return Kind::CtrlU;
  case 0x17:
    return Kind::CtrlW;
  default:
    return Kind::Unknown;
  }
}

// 粘贴内容可能使用 CRLF 或单独的 CR 作为换行；统一成 '\n'，
// 避免编辑器把 '\r' 当成普通字符（终端渲染时会把光标移回行首）。
std::string normalize_paste_newlines(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      if (i + 1 < text.size() && text[i + 1] == '\n') {
        ++i;
      }
      out.push_back('\n');
    } else {
      out.push_back(text[i]);
    }
  }
  return out;
}

// CSI 参数：按 ';' 分割，每段只取 ':' 前的数字（Kitty 事件类型等被忽略）。
std::vector<int> parse_csi_params(std::string_view params) {
  std::vector<int> out;
  std::size_t start = 0;
  while (start <= params.size()) {
    const std::size_t semi = params.find(';', start);
    const std::string_view piece = params.substr(
        start, semi == std::string_view::npos ? std::string_view::npos : semi - start);
    const std::size_t colon = piece.find(':');
    const std::string_view number = piece.substr(0, colon);
    int value = 0;
    for (char c : number) {
      if (c < '0' || c > '9') {
        value = 0;
        break;
      }
      value = value * 10 + (c - '0');
    }
    out.push_back(value);
    if (semi == std::string_view::npos) {
      break;
    }
    start = semi + 1;
  }
  return out;
}

// CSI-u 的修饰键值：1 表示无修饰，否则 bits-1；
// bit 0=shift, 1=alt, 2=ctrl, 3=meta。
unsigned decode_csi_modifiers(int encoded) {
  if (encoded <= 1) {
    return 0;
  }
  const unsigned bits = static_cast<unsigned>(encoded - 1);
  unsigned out = 0;
  if ((bits & 1u) != 0) {
    out |= kModShift;
  }
  if ((bits & 2u) != 0) {
    out |= kModAlt;
  }
  if ((bits & 4u) != 0) {
    out |= kModCtrl;
  }
  if ((bits & 8u) != 0) {
    out |= kModMeta;
  }
  return out;
}

std::string utf8_encode(char32_t cp) {
  std::string out;
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
  return out;
}

// CSI-u / modifyOtherKeys 的 keycode → Key。特殊键沿用现有 Kind，
// 可打印字符生成 Char（text 为 UTF-8）；Shift 保留在 modifiers 中。
Key key_from_codepoint(int code, unsigned modifiers) {
  Key key;
  key.modifiers = modifiers;
  switch (code) {
  case 9:
    key.kind = Kind::Tab;
    return key;
  case 13:
    key.kind = Kind::Enter;
    return key;
  case 27:
    key.kind = Kind::Escape;
    return key;
  case 127:
  case 8:
    key.kind = Kind::Backspace;
    return key;
  // Kitty functional key codes。
  case 57344:
    key.kind = Kind::Escape;
    return key;
  case 57345:
    key.kind = Kind::Enter;
    return key;
  case 57346:
    key.kind = Kind::Tab;
    return key;
  case 57347:
    key.kind = Kind::Backspace;
    return key;
  case 57349:
    key.kind = Kind::Delete;
    return key;
  case 57350:
    key.kind = Kind::Left;
    return key;
  case 57351:
    key.kind = Kind::Right;
    return key;
  case 57352:
    key.kind = Kind::Up;
    return key;
  case 57353:
    key.kind = Kind::Down;
    return key;
  case 57354:
    key.kind = Kind::PageUp;
    return key;
  case 57355:
    key.kind = Kind::PageDown;
    return key;
  case 57356:
    key.kind = Kind::Home;
    return key;
  case 57357:
    key.kind = Kind::End;
    return key;
  default:
    break;
  }
  if (code >= 32 && code != 127) {
    // Shift+字母在部分终端仍上报小写码点；无 Ctrl/Alt/Meta 时转成大写。
    // Shift+符号按 US 布局映射（modifyOtherKeys 上报的是未移位码点）。
    if ((modifiers & kModShift) != 0 &&
        (modifiers & (kModCtrl | kModAlt | kModMeta)) == 0) {
      if (code >= 'a' && code <= 'z') {
        code -= 32;
      } else {
        switch (code) {
        case '1': code = '!'; break;
        case '2': code = '@'; break;
        case '3': code = '#'; break;
        case '4': code = '$'; break;
        case '5': code = '%'; break;
        case '6': code = '^'; break;
        case '7': code = '&'; break;
        case '8': code = '*'; break;
        case '9': code = '('; break;
        case '0': code = ')'; break;
        case '-': code = '_'; break;
        case '=': code = '+'; break;
        case '[': code = '{'; break;
        case ']': code = '}'; break;
        case '\\': code = '|'; break;
        case ';': code = ':'; break;
        case '\'': code = '"'; break;
        case ',': code = '<'; break;
        case '.': code = '>'; break;
        case '/': code = '?'; break;
        case '`': code = '~'; break;
        default: break;
        }
      }
    }
    key.kind = Kind::Char;
    key.text = utf8_encode(static_cast<char32_t>(code));
    return key;
  }
  key.kind = Kind::Unknown;
  return key;
}

} // namespace

bool KeyParser::awaiting_escape() const noexcept {
  return pending_.size() == 1 && static_cast<unsigned char>(pending_[0]) == 0x1B;
}

std::vector<Key> KeyParser::flush_pending() {
  if (!awaiting_escape()) {
    return {};
  }
  pending_.clear();
  return {Key{Kind::Escape, {}}};
}

std::vector<Key> KeyParser::feed(std::string_view bytes) {
  pending_.append(bytes);

  std::vector<Key> keys;
  std::size_t i = 0;

  while (i < pending_.size()) {
    const unsigned char byte = static_cast<unsigned char>(pending_[i]);

    if (byte == 0x1B) {
      // ESC 序列：等待后续字节；单独 ESC 在下一次输入时按 Escape 处理。
      if (i + 1 >= pending_.size()) {
        break;
      }
      const char next = pending_[i + 1];
      if (next != '[' && next != 'O') {
        // ESC + CR/LF 是 Alt+Enter（部分终端也用这个序列表示 Shift+Enter）。
        // 必须先识别，否则会被拆成 Escape + Enter，运行中误触发中止。
        if (next == '\r' || next == '\n') {
          keys.push_back(Key{Kind::AltEnter, {}});
          i += 2;
          continue;
        }
        // ESC + 可打印 ASCII 是 Alt+<char>；ESC+DEL 是 Alt+Backspace。
        const unsigned char alt_byte = static_cast<unsigned char>(next);
        if (alt_byte >= 32 && alt_byte < 127) {
          Key key;
          key.kind = Kind::Char;
          key.text = std::string(1, next);
          key.modifiers = kModAlt;
          keys.push_back(std::move(key));
          i += 2;
          continue;
        }
        if (alt_byte == 0x7F || alt_byte == 0x08) {
          Key key{Kind::Backspace};
          key.modifiers = kModAlt;
          keys.push_back(std::move(key));
          i += 2;
          continue;
        }
        keys.push_back(Key{Kind::Escape, {}});
        ++i;
        continue;
      }

      // 找 CSI 终止字节（0x40..0x7E）。
      std::size_t end = i + 2;
      while (end < pending_.size()) {
        const unsigned char c = static_cast<unsigned char>(pending_[end]);
        if (c >= 0x40 && c <= 0x7E) {
          break;
        }
        ++end;
      }
      if (end >= pending_.size()) {
        break; // 不完整
      }

      const std::string_view params = std::string_view{pending_}.substr(i + 2, end - i - 2);
      const char final = pending_[end];

      if (next == '[' && !params.empty() && params.front() == '<' &&
          (final == 'M' || final == 'm')) {
        MouseEvent mouse;
        mouse.pressed = final == 'M';
        int values[3] = {0, 0, 0};
        std::size_t count = 0;
        std::size_t cursor = 0;
        const std::string_view body = params.substr(1);
        bool valid = true;
        while (count < 3 && cursor <= body.size()) {
          const std::size_t semi = body.find(';', cursor);
          const std::string_view piece = body.substr(
              cursor, semi == std::string_view::npos ? std::string_view::npos : semi - cursor);
          if (piece.empty() || piece.size() > 6 ||
              !std::all_of(piece.begin(), piece.end(),
                           [](char c) { return c >= '0' && c <= '9'; })) {
            valid = false;
            break;
          }
          values[count++] = std::stoi(std::string{piece});
          if (semi == std::string_view::npos) {
            break;
          }
          cursor = semi + 1;
        }
        if (valid && count == 3) {
          mouse.button = values[0];
          mouse.x = values[1];
          mouse.y = values[2];
          keys.push_back(Key{Kind::Mouse, {}, 0, mouse});
        } else {
          keys.push_back(Key{Kind::Unknown, {}, {}});
        }
        i = end + 1;
        continue;
      }

      if (next == 'O') {
        if (final == 'H') {
          keys.push_back(Key{Kind::Home, {}});
        } else if (final == 'F') {
          keys.push_back(Key{Kind::End, {}});
        } else {
          keys.push_back(Key{Kind::Unknown, {}});
        }
        i = end + 1;
        continue;
      }

      if (final == 'u') {
        const auto values = parse_csi_params(params);
        const int code = values.empty() ? 0 : values[0];
        const unsigned mods = decode_csi_modifiers(values.size() > 1 ? values[1] : 1);
        // Kitty 事件类型：code;mods:event。3 = release，忽略。
        int event = 1;
        const std::size_t colon = params.rfind(':');
        if (colon != std::string_view::npos) {
          int value = 0;
          for (std::size_t k = colon + 1; k < params.size(); ++k) {
            const char c = params[k];
            if (c < '0' || c > '9') {
              value = 0;
              break;
            }
            value = value * 10 + (c - '0');
          }
          if (value > 0) {
            event = value;
          }
        }
        if (event != 3 && code > 0) {
          Key key = key_from_codepoint(code, mods);
          if (key.kind != Kind::Unknown) {
            keys.push_back(std::move(key));
          }
        }
        i = end + 1;
        continue;
      }

      if (final == 'Z') {
        // Shift+Tab（backtab）。
        Key key{Kind::Tab};
        key.modifiers = kModShift;
        keys.push_back(std::move(key));
        i = end + 1;
        continue;
      }

      if (final == '~') {
        const auto values = parse_csi_params(params);
        // xterm modifyOtherKeys: CSI 27 ; mods ; code ~
        if (values.size() >= 3 && values[0] == 27) {
          const unsigned mods = decode_csi_modifiers(values[1]);
          Key key = key_from_codepoint(values[2], mods);
          if (key.kind != Kind::Unknown) {
            keys.push_back(std::move(key));
          }
          i = end + 1;
          continue;
        }
        if (!values.empty() && values[0] == 200) {
          // bracketed paste：读到 201 结束标记。
          const std::string terminator = "\x1b[201~";
          const std::size_t start = end + 1;
          const std::size_t stop = pending_.find(terminator, start);
          if (stop == std::string::npos) {
            break; // 等待完整粘贴内容
          }
          keys.push_back(Key{Kind::Paste,
                             normalize_paste_newlines(
                                 std::string_view{pending_}.substr(start, stop - start))});
          i = stop + terminator.size();
          continue;
        }
        const int number = values.empty() ? 0 : values[0];
        const unsigned mods = decode_csi_modifiers(values.size() > 1 ? values[1] : 1);
        Kind kind = Kind::Unknown;
        if (number == 1 || number == 7) {
          kind = Kind::Home;
        } else if (number == 4 || number == 8) {
          kind = Kind::End;
        } else if (number == 3) {
          kind = Kind::Delete;
        } else if (number == 5) {
          kind = Kind::PageUp;
        } else if (number == 6) {
          kind = Kind::PageDown;
        }
        if (kind != Kind::Unknown) {
          Key key{kind};
          key.modifiers = mods;
          keys.push_back(std::move(key));
        } else {
          keys.push_back(Key{Kind::Unknown, {}});
        }
        i = end + 1;
        continue;
      }

      Kind special = Kind::Unknown;
      if (final == 'A') {
        special = Kind::Up;
      } else if (final == 'B') {
        special = Kind::Down;
      } else if (final == 'C') {
        special = Kind::Right;
      } else if (final == 'D') {
        special = Kind::Left;
      } else if (final == 'H') {
        special = Kind::Home;
      } else if (final == 'F') {
        special = Kind::End;
      }
      if (special != Kind::Unknown) {
        const auto values = parse_csi_params(params);
        const unsigned mods = decode_csi_modifiers(values.size() > 1 ? values[1] : 1);
        Key key{special};
        key.modifiers = mods;
        keys.push_back(std::move(key));
      } else {
        keys.push_back(Key{Kind::Unknown, {}});
      }
      i = end + 1;
      continue;
    }

    // Enter 是 CR；LF (0x0A) 是 Ctrl+J，交给通用控制键分支，
    // 以便绑定为“插入换行”而不是提交。
    if (byte == '\r') {
      keys.push_back(Key{Kind::Enter, {}});
      ++i;
      continue;
    }
    if (byte == 0x7F || byte == 0x08) {
      keys.push_back(Key{Kind::Backspace, {}});
      ++i;
      continue;
    }
    if (byte == '\t') {
      keys.push_back(Key{Kind::Tab, {}});
      ++i;
      continue;
    }
    if (byte < 0x20) {
      const Kind kind = control_key(byte);
      if (kind == Kind::Unknown && byte >= 0x01 && byte <= 0x1A) {
        keys.push_back(Key{Kind::CtrlOther, {}, static_cast<char>('a' + byte - 1)});
      } else {
        keys.push_back(Key{kind, {}});
      }
      ++i;
      continue;
    }

    if (byte < 0x80) {
      keys.push_back(Key{Kind::Char, std::string(1, static_cast<char>(byte))});
      ++i;
      continue;
    }

    const std::size_t length = utf8_sequence_length(byte);
    if (length == 0) {
      keys.push_back(Key{Kind::Unknown, {}});
      ++i;
      continue;
    }
    if (i + length > pending_.size()) {
      break; // 等待续字节
    }
    keys.push_back(Key{Kind::Char, pending_.substr(i, length)});
    i += length;
  }

  pending_.erase(0, i);
  return keys;
}

} // namespace pi::tui
