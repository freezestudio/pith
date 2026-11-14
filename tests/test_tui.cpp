#include "tui/key_parser.hpp"
#include "tui/line_editor.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

using pi::tui::Key;
using pi::tui::KeyParser;
using pi::tui::LineEditor;

void test_editor_basic() {
  LineEditor editor;
  editor.insert("hello");
  check(editor.text() == "hello" && editor.cursor() == 5, "editor: 插入");

  editor.move_left();
  editor.move_left();
  check(editor.cursor() == 3, "editor: 左移");
  editor.insert("X");
  check(editor.text() == "helXlo", "editor: 中间插入");

  editor.backspace();
  check(editor.text() == "hello", "editor: 退格");

  editor.move_home();
  editor.delete_forward();
  check(editor.text() == "ello", "editor: 前向删除");

  editor.move_end();
  editor.delete_to_start();
  check(editor.empty() && editor.cursor() == 0, "editor: Ctrl-U");
}

void test_editor_utf8() {
  LineEditor editor;
  editor.insert("你好a");
  check(editor.cursor() == 7, "editor: UTF-8 光标在末尾");

  editor.move_left();
  check(editor.cursor() == 6, "editor: 跨过多字节字符");
  editor.insert("！");
  check(editor.text() == "你好！a", "editor: 多字节中间插入");

  editor.backspace();
  check(editor.text() == "你好a", "editor: 退格删除整个码点");
  check(editor.cursor() == 6, "editor: 退格后光标");
}

void test_editor_words() {
  LineEditor editor;
  editor.insert("foo bar baz");
  editor.move_word_left();
  check(editor.cursor() == 8, "editor: 词左移一次");
  editor.move_word_left();
  check(editor.cursor() == 4, "editor: 词左移两次");
  editor.delete_word_backward();
  check(editor.text() == "bar baz", "editor: 删除前一个词");

  editor.move_word_right();
  check(editor.cursor() == 3, "editor: 词右移");
}

void test_editor_history() {
  LineEditor editor;
  editor.insert("one");
  check(editor.take() == "one", "editor: 提交文本");
  editor.insert("two");
  check(editor.take() == "two", "editor: 第二次提交");

  check(editor.history_prev(), "editor: 上一条");
  check(editor.text() == "two", "editor: 历史顺序 1");
  check(editor.history_prev(), "editor: 再上一条");
  check(editor.text() == "one", "editor: 历史顺序 2");
  check(!editor.history_prev(), "editor: 到达历史顶部");

  check(editor.history_next(), "editor: 下一条");
  check(editor.text() == "two", "editor: 下一条内容");
  check(editor.history_next(), "editor: 回到草稿");
  check(editor.empty(), "editor: 草稿为空");

  editor.insert("draft");
  check(editor.history_prev(), "editor: 从草稿进入历史");
  check(editor.history_next(), "editor: 返回草稿");
  check(editor.text() == "draft", "editor: 草稿恢复");

  editor.clear();
  editor.insert("two");
  check(editor.take() == "two", "editor: 重复提交");
  check(editor.history_prev(), "editor: 历史仍可用");
  check(editor.text() == "two", "editor: 最近历史");
  check(editor.history_prev(), "editor: 重复项未重复入栈");
  check(editor.text() == "one", "editor: 重复项去重后为 one");
  check(!editor.history_prev(), "editor: 到达历史顶部 2");
}

std::vector<Key> feed(KeyParser& parser, std::string_view bytes) {
  return parser.feed(bytes);
}

void test_key_parser() {
  KeyParser parser;

  auto keys = feed(parser, "a");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Char && keys[0].text == "a",
        "keys: 普通字符");

  keys = feed(parser, "\x1b");
  check(keys.empty(), "keys: 单独 ESC 等待后续");
  keys = feed(parser, "a");
  check(keys.size() == 2 && keys[0].kind == Key::Kind::Escape && keys[1].kind == Key::Kind::Char,
        "keys: ESC 后普通字符");

  keys = feed(parser, "\x1b[");
  check(keys.empty(), "keys: 不完整 CSI");
  keys = feed(parser, "A");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Up, "keys: 方向键");

  keys = feed(parser, "\x1b[3~");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Delete, "keys: Delete");

  keys = feed(parser, "\x1b[H");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Home, "keys: Home");
  keys = feed(parser, "\x1b[4~");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::End, "keys: End");

  keys = feed(parser, "\x03");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::CtrlC, "keys: Ctrl-C");

  keys = feed(parser, "\r");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Enter, "keys: Enter");

  // UTF-8 分片
  keys = feed(parser, "\xE4\xBD");
  check(keys.empty(), "keys: UTF-8 前半等待");
  keys = feed(parser, "\xA0");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Char && keys[0].text == "你",
        "keys: UTF-8 拼接");

  keys = feed(parser, "\x1b[200~line1\nline2\x1b[201~");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Char && keys[0].text == "line1 line2",
        "keys: bracketed paste 折叠换行");
}

} // namespace

int main() {
  test_editor_basic();
  test_editor_utf8();
  test_editor_words();
  test_editor_history();
  test_key_parser();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("tui: all checks passed");
  return 0;
}
