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

// 把粘贴文本里的换行折叠为空格（单行编辑器）。
std::string flatten_paste(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    if (c == '\r' || c == '\n') {
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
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

      if (final == 'A') {
        keys.push_back(Key{Kind::Up, {}});
      } else if (final == 'B') {
        keys.push_back(Key{Kind::Down, {}});
      } else if (final == 'C') {
        keys.push_back(Key{Kind::Right, {}});
      } else if (final == 'D') {
        keys.push_back(Key{Kind::Left, {}});
      } else if (final == 'H') {
        keys.push_back(Key{Kind::Home, {}});
      } else if (final == 'F') {
        keys.push_back(Key{Kind::End, {}});
      } else if (final == '~') {
        if (params == "1" || params == "7") {
          keys.push_back(Key{Kind::Home, {}});
        } else if (params == "4" || params == "8") {
          keys.push_back(Key{Kind::End, {}});
        } else if (params == "3") {
          keys.push_back(Key{Kind::Delete, {}});
        } else if (params == "5") {
          keys.push_back(Key{Kind::PageUp, {}});
        } else if (params == "6") {
          keys.push_back(Key{Kind::PageDown, {}});
        } else if (params == "200") {
          // bracketed paste：读到 201 结束标记。
          const std::string terminator = "\x1b[201~";
          const std::size_t start = end + 1;
          const std::size_t stop = pending_.find(terminator, start);
          if (stop == std::string::npos) {
            break; // 等待完整粘贴内容
          }
          keys.push_back(Key{
              Kind::Char, flatten_paste(std::string_view{pending_}.substr(start, stop - start))});
          i = stop + terminator.size();
          continue;
        } else {
          keys.push_back(Key{Kind::Unknown, {}});
        }
      } else {
        keys.push_back(Key{Kind::Unknown, {}});
      }
      i = end + 1;
      continue;
    }

    if (byte == '\r' || byte == '\n') {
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
