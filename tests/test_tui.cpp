#include "tui/plugin_ui.hpp"
#include "platform/process.hpp"
#include "base/fs.hpp"
#include "session/store.hpp"
#include "tui/cache_notice.hpp"
#include "tui/terminal_protocol.hpp"
#include "tui/resume_command.hpp"
#include "config/paths.hpp"
#include "tui/tool_view.hpp"
#include "tui/transcript_model.hpp"
#include "tui/pickers.hpp"
#include "tui/app_helpers.hpp"
#include "frontend/tui/plugin_panel.hpp"
#include "plugin/manifest.hpp"
#include "plugin/signature.hpp"
#include "tui/clipboard.hpp"
#include "tui/completion.hpp"
#include "tui/component.hpp"
#include "tui/external_editor.hpp"
#include "tui/format.hpp"
#include "tui/key_parser.hpp"
#include "tui/keybindings.hpp"
#include "tui/line_editor.hpp"
#include "tui/markdown.hpp"
#include "tui/search.hpp"
#include "tui/theme.hpp"
#include "tui/terminal_image.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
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

  editor.set_text("hello", 2);
  check(editor.text() == "hello" && editor.cursor() == 2, "editor: set_text");
  editor.insert("X");
  check(editor.text() == "heXllo", "editor: set_text 后插入");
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

void test_editor_multiline() {
  LineEditor editor;
  editor.insert("ab\ncde");
  check(editor.text() == "ab\ncde" && editor.cursor() == 6, "editor: 多行插入");
  check(!editor.at_first_line(), "editor: 末行不是首行");
  check(editor.at_last_line(), "editor: 末行判断 1");

  editor.move_up();
  check(editor.cursor() == 2, "editor: 上移到首行同列");
  check(editor.at_first_line(), "editor: 到首行");
  check(!editor.move_up(), "editor: 首行无法继续上移");

  editor.move_down();
  check(editor.cursor() == 6, "editor: 下移到末行同列");
  check(!editor.move_down(), "editor: 末行无法继续下移");

  // CJK 显示列保持
  editor.set_text("你好\nabcd", 0);
  editor.move_end();
  check(editor.cursor() == 6, "editor: 首行 End");
  editor.move_up();  // 已在首行
  editor.move_down();
  check(editor.cursor() == 11, "editor: 按显示列下移");
  editor.move_up();
  check(editor.cursor() == 6, "editor: 按显示列上移");

  // Home/End 只作用于当前行
  editor.set_text("one\ntwo", 5);
  editor.move_home();
  check(editor.cursor() == 4, "editor: 当前行 Home");
  editor.move_end();
  check(editor.cursor() == 7, "editor: 当前行 End");

  // Ctrl-U / Ctrl-K 只作用于当前行
  editor.set_text("one\ntwo", 6);
  editor.delete_to_start();
  check(editor.text() == "one\no" && editor.cursor() == 4, "editor: 当前行删到行首");
  editor.set_text("one\ntwo", 5);
  editor.delete_to_end();
  check(editor.text() == "one\nt" && editor.cursor() == 5, "editor: 当前行删到行尾");

  // 跨行退格/删除合并行
  editor.set_text("a\nb", 2);
  editor.backspace();
  check(editor.text() == "ab" && editor.cursor() == 1, "editor: 行首退格合并");
  editor.set_text("a\nb", 1);
  editor.delete_forward();
  check(editor.text() == "ab" && editor.cursor() == 1, "editor: 行尾前向删除合并");

  // 多行历史
  editor.set_text("multi\nline", 10);
  check(editor.take() == "multi\nline", "editor: 多行提交");
  check(editor.history_prev() && editor.text() == "multi\nline", "editor: 多行历史");
}

void test_terminal_image() {
  using pi::tui::ImageProtocol;
  pi::platform::set_env("TERM", "xterm-kitty");
  pi::platform::unset_env("TERM_PROGRAM");
  pi::platform::unset_env("LC_TERMINAL");
  pi::platform::unset_env("PITH_INLINE_IMAGES");
  // kitty 集成会设置这些变量；不清理会让下面的 iTerm2 断言在 kitty 终端里失败。
  pi::platform::unset_env("KITTY_WINDOW_ID");
  pi::platform::unset_env("KITTY_PID");
  check(pi::tui::detect_image_protocol() == ImageProtocol::Kitty, "image: 检测 kitty");
  const std::string base64(5000, 'A');
  const std::string sequence =
      pi::tui::inline_image_sequence(ImageProtocol::Kitty, "image/png", base64, 40);
  check(sequence.find("\x1b_G") != std::string::npos, "image: kitty 序列");
  check(sequence.find("m=1;") != std::string::npos, "image: kitty 分块");
  check(sequence.find("\x1b\\") != std::string::npos, "image: kitty 结束");
  const std::string transmit = pi::tui::kitty_transmit_sequence(base64, 7);
  check(transmit.find("a=t,f=100,i=7") != std::string::npos, "image: kitty 传输 id");
  const std::string place = pi::tui::kitty_place_sequence(7, 40, 10);
  check(place.find("a=p,i=7,p=7,c=40,r=10") != std::string::npos, "image: kitty 放置");
  check(pi::tui::kitty_delete_all_sequence() == "\x1b_Ga=d,d=A\x1b\\", "image: kitty 删除");

  pi::platform::set_env("TERM", "xterm");
  pi::platform::set_env("TERM_PROGRAM", "iTerm.app");
  check(pi::tui::detect_image_protocol() == ImageProtocol::Iterm2, "image: 检测 iTerm2");
  const std::string iterm =
      pi::tui::inline_image_sequence(ImageProtocol::Iterm2, "image/jpeg", "AAAA", 30);
  check(iterm.starts_with("\x1b]1337;File=inline=1;"), "image: iTerm2 序列");

  pi::platform::set_env("PITH_INLINE_IMAGES", "0");
  check(pi::tui::detect_image_protocol() == ImageProtocol::None, "image: 可禁用");
  pi::platform::unset_env("PITH_INLINE_IMAGES");
  pi::platform::unset_env("TERM_PROGRAM");
  pi::platform::set_env("TERM", "xterm");
}

void test_editor_paste_markers() {
  LineEditor editor;
  std::string big;
  for (int i = 1; i <= 11; ++i) {
    if (i > 1) {
      big.push_back('\n');
    }
    big += "line " + std::to_string(i);
  }
  editor.insert_paste(big);
  check(editor.text().find("[paste #1 +11 lines]") != std::string::npos,
        "editor: 大粘贴使用占位符");
  check(editor.expanded_text() == big, "editor: 占位符展开");
  check(editor.take() == big, "editor: 提交时展开粘贴");
  check(editor.history_prev() && editor.text() == big, "editor: 历史保存展开文本");

  LineEditor small;
  small.insert_paste("a\nb");
  check(small.text() == "a\nb", "editor: 小粘贴直接插入");

  LineEditor long_text;
  const std::string text(2001, 'x');
  long_text.insert_paste(text);
  check(long_text.text().find("2001 chars") != std::string::npos,
        "editor: 超长单行使用字符占位符");
  check(long_text.expanded_text() == text, "editor: 字符占位符展开");
}

void test_editor_undo_yank() {
  LineEditor editor;
  editor.insert("abc");
  check(editor.can_undo(), "editor: 有可撤销编辑");
  check(editor.undo() && editor.empty(), "editor: 连续输入合并为一次撤销");

  editor.insert("hello world");
  editor.delete_word_backward();
  check(editor.text() == "hello ", "editor: kill 删除词");
  editor.yank();
  check(editor.text() == "hello world", "editor: yank 恢复词");
  check(editor.undo() && editor.text() == "hello ", "editor: 撤销 yank");
  check(editor.undo() && editor.text() == "hello world", "editor: 撤销删除");

  editor.move_left();
  editor.insert("X");
  check(editor.undo() && editor.text() == "hello world", "editor: 光标移动打断 undo 分组");
  check(editor.undo() && editor.empty(), "editor: 撤销到最初");

  editor.insert("foo bar");
  editor.move_home();
  editor.delete_word_forward();
  check(editor.text() == " bar", "editor: 删除下一个词");
  editor.yank();
  check(editor.text() == "foo bar", "editor: yank 恢复删除的下一个词");

  LineEditor pop;
  pop.insert("one two three");
  pop.move_end();
  pop.delete_word_backward();
  pop.delete_word_backward();
  pop.yank();
  check(pop.text() == "one two ", "editor: yank 最近 kill");
  pop.yank_pop();
  check(pop.text() == "one three", "editor: yank-pop 切换到更早 kill");

  editor.insert("tmp");
  editor.take();
  check(!editor.can_undo() && !editor.undo(), "editor: 提交后清空 undo");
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
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Char && keys[0].text == "a" &&
            (keys[0].modifiers & pi::tui::kModAlt) != 0,
        "keys: ESC+字符是 Alt+字符");

  keys = feed(parser, "\x1b");
  check(keys.empty() && parser.awaiting_escape(), "keys: 单独 ESC 等待 flush");
  keys = parser.flush_pending();
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Escape && !parser.awaiting_escape(),
        "keys: 超时 flush ESC");
  keys = feed(parser, "a");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Char && keys[0].modifiers == 0,
        "keys: flush 后普通字符");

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

  keys = feed(parser, "\x1b[5~");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::PageUp, "keys: PageUp");
  keys = feed(parser, "\x1b[6~");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::PageDown, "keys: PageDown");

  keys = feed(parser, "\x03");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::CtrlC, "keys: Ctrl-C");

  keys = feed(parser, "\x19");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::CtrlOther && keys[0].ctrl == 'y',
        "keys: 通用 Ctrl+字母");

  keys = feed(parser, "\x1b\r");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::AltEnter,
        "keys: ESC+CR 是 Alt+Enter，不是 Escape+Enter");

  keys = feed(parser, "\x1b[13;2u");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Enter &&
            (keys[0].modifiers & pi::tui::kModShift) != 0,
        "keys: CSI-u Shift+Enter");

  keys = feed(parser, "\x1b[97;5u");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Char && keys[0].text == "a" &&
            (keys[0].modifiers & pi::tui::kModCtrl) != 0,
        "keys: CSI-u Ctrl+A");

  keys = feed(parser, "\x1b[49;2u");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Char && keys[0].text == "!" &&
            (keys[0].modifiers & pi::tui::kModShift) != 0,
        "keys: CSI-u Shift+1 映射为 !");

  keys = feed(parser, "\x1b[27;5;99~");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Char && keys[0].text == "c" &&
            (keys[0].modifiers & pi::tui::kModCtrl) != 0,
        "keys: modifyOtherKeys Ctrl+C");

  keys = feed(parser, "\x1b[1;2A");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Up &&
            (keys[0].modifiers & pi::tui::kModShift) != 0,
        "keys: Shift+Up");

  keys = feed(parser, "\x1b[3;5~");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Delete &&
            (keys[0].modifiers & pi::tui::kModCtrl) != 0,
        "keys: Ctrl+Delete");

  keys = feed(parser, "\x1b[Z");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Tab &&
            (keys[0].modifiers & pi::tui::kModShift) != 0,
        "keys: Shift+Tab");

  keys = feed(parser, "\x1b[13;2:3u");
  check(keys.empty(), "keys: Kitty release 事件忽略");

  keys = feed(parser, "\x1b[1;5F");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::End &&
            (keys[0].modifiers & pi::tui::kModCtrl) != 0,
        "keys: Ctrl+End");

  keys = feed(parser, "\r");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Enter, "keys: Enter");

  // UTF-8 分片
  keys = feed(parser, "\xE4\xBD");
  check(keys.empty(), "keys: UTF-8 前半等待");
  keys = feed(parser, "\xA0");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Char && keys[0].text == "你",
        "keys: UTF-8 拼接");

  keys = feed(parser, "\x1b[200~line1\r\nline2\rline3\x1b[201~");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Paste &&
            keys[0].text == "line1\nline2\nline3",
        "keys: bracketed paste 统一换行");

  keys = feed(parser, "\n");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::CtrlOther && keys[0].ctrl == 'j',
        "keys: LF 是 Ctrl+J");

  keys = feed(parser, "\x1b[<64;10;5M");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Mouse && keys[0].mouse.button == 64 &&
            keys[0].mouse.pressed && keys[0].mouse.x == 10 && keys[0].mouse.y == 5,
        "keys: 滚轮上");
  keys = feed(parser, "\x1b[<0;3;7m");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Mouse && keys[0].mouse.button == 0 &&
            !keys[0].mouse.pressed && keys[0].mouse.x == 3 && keys[0].mouse.y == 7,
        "keys: 左键释放");
  keys = feed(parser, "\x1b[<0;1");
  check(keys.empty(), "keys: 鼠标序列等待");
  keys = feed(parser, "2;3M");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Mouse && keys[0].mouse.x == 12 &&
            keys[0].mouse.y == 3,
        "keys: 鼠标序列拼接");
  keys = feed(parser, "\x1b[<1234567;1;2M");
  check(keys.size() == 1 && keys[0].kind == Key::Kind::Unknown, "keys: 非法鼠标序列");
}

void test_markdown() {
  pi::tui::MarkdownRenderer markdown(false);
  check(markdown.feed("# Title\n") == " Title\n", "markdown: 标题");
  check(markdown.feed("**bold** and `code`\n") == " bold and code\n", "markdown: 行内样式");
  check(markdown.feed("[x](https://e.com)\n") == " x (https://e.com)\n", "markdown: 链接");
  check(markdown.feed("$x^2 + \\alpha$\n") == " x² + α\n", "markdown: 行内 LaTeX");
  check(markdown.feed("$\\frac{a}{b}$\n") == " a/b\n", "markdown: LaTeX frac");
  const std::string mermaid =
      markdown.feed("```mermaid\ngraph TD\nA[Start] --> B[End]\n```\n");
  check(mermaid.find("[Start]") != std::string::npos &&
            mermaid.find("[End]") != std::string::npos,
        "markdown: mermaid 近似");
  check(markdown.feed("```cpp\nint x = 1;\n```\n") == " ```cpp\n  int x = 1;\n ```\n",
        "markdown: 代码围栏");
  check(markdown.feed("partial") == "", "markdown: 未完成行缓冲");
  check(markdown.flush() == " partial\n", "markdown: flush");
  check(markdown.flush().empty(), "markdown: flush 后清空");

  pi::tui::MarkdownRenderer colored(true);
  const std::string styled = colored.feed("# Title\n");
  check(styled.find("\x1b[") != std::string::npos, "markdown: 颜色");
  colored.reset();
  const std::string code = colored.feed("```cpp\nint x = 42; // note\n```\n");
  check(code.find("\x1b[36m") != std::string::npos, "markdown: 关键字着色");
  check(code.find("\x1b[33m") != std::string::npos, "markdown: 数字着色");
  check(code.find("\x1b[2m") != std::string::npos, "markdown: 注释着色");

  pi::tui::MarkdownRenderer table(false);
  table.set_width(80);
  const std::string rendered_table =
      table.feed("| Name | Age |\n| --- | ---: |\n| Alice | 30 |\n\nAfter\n");
  check(rendered_table.find("Name") != std::string::npos &&
            rendered_table.find("Alice") != std::string::npos,
        "markdown: 表格内容");
  check(rendered_table.find("\u2502") != std::string::npos, "markdown: 表格分隔");
  check(rendered_table.find("\u253c") != std::string::npos, "markdown: 表格横线");
  check(rendered_table.find("After") != std::string::npos, "markdown: 表格后段落");

  pi::tui::MarkdownRenderer flush_table(false);
  check(flush_table.feed("| A | B |\n| --- | --- |\n| 1 | 2 |\n").find("A") == std::string::npos,
        "markdown: 表格缓冲");
  check(flush_table.flush().find("\u2502") != std::string::npos, "markdown: 表格 flush");

  pi::tui::MarkdownRenderer nested(false);
  const std::string nested_out = nested.feed("- a\n  - b\n    - c\n");
  check(nested_out.find(" - a\n") != std::string::npos, "markdown: 列表一级");
  check(nested_out.find("   - b\n") != std::string::npos, "markdown: 列表二级");
  check(nested_out.find("     - c\n") != std::string::npos, "markdown: 列表三级");
}

void test_theme() {
  using pi::tui::ansi_for_color;
  using pi::tui::builtin_theme;
  using pi::tui::find_theme;
  using pi::tui::load_theme_file;

  check(builtin_theme("dark").accent == "\x1b[36m", "theme: dark accent");
  check(builtin_theme("light").accent == "\x1b[34m", "theme: light accent");
  check(ansi_for_color("brightGreen") == "\x1b[92m", "theme: color name");
  check(ansi_for_color("default").empty(), "theme: default");
  check(ansi_for_color("\x1b[36m") == "\x1b[36m", "theme: raw ansi");

  const auto dir = std::filesystem::temp_directory_path() /
                   ("pith-theme-test-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir / "agent" / "themes");
  {
    std::ofstream out(dir / "agent" / "themes" / "custom.json", std::ios::binary);
    out << R"({"name":"custom","extends":"light","colors":{"accent":"red","success":"brightGreen"},"boldHeadings":false})";
  }
  const auto theme = load_theme_file(dir / "agent" / "themes" / "custom.json");
  check(theme && theme->name == "custom", "theme: 加载");
  check(theme && theme->accent == "\x1b[31m", "theme: 覆盖 accent");
  check(theme && theme->success == "\x1b[92m", "theme: 覆盖 success");
  check(theme && !theme->bold_headings, "theme: boldHeadings");
  const auto found = find_theme("custom", dir / "agent", {}, false);
  check(found && found->name == "custom", "theme: find_theme");
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

void test_output_format() {
  const std::string preview = pi::tui::format_output_preview("a\nb\nc\nd\ne\nf\ng\nh\n");
  check(preview.find("g") == std::string::npos, "format: 预览截断");
  check(preview.find("\u2026") != std::string::npos, "format: 预览省略号");
  check(pi::tui::format_output_preview("a\nb\nc\nd\ne\nf\n").find("\u2026") == std::string::npos,
        "format: 六行无省略号");
  check(pi::tui::format_output_preview("\n\n") == "(no output)", "format: 空输出");

  const auto lines = pi::tui::format_indented_lines("a\n\nb\n");
  check(lines.size() == 3, "format: 行数");
  if (lines.size() == 3) {
    check(lines[0] == " a" && lines[1] == " " && lines[2] == " b", "format: 缩进与空行");
  }
  const auto long_line = pi::tui::format_output_preview(std::string(300, 'x'), 6, 10);
  check(long_line.find("\u2026") != std::string::npos, "format: 长行截断");
}

void test_clipboard() {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("pith-clip-test-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  const auto target = dir / "clip.txt";
  const std::string command = "cat > '" + pi::fs::to_utf8(target) + "'";
  pi::platform::set_env("PITH_CLIPBOARD_CMD", command.c_str());

  check(pi::tui::copy_to_clipboard("clip-text").has_value(), "clipboard: 写入成功");
  std::ifstream in(target, std::ios::binary);
  const std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  check(content == "clip-text", "clipboard: 内容一致");

  pi::platform::set_env("PITH_CLIPBOARD_CMD", "false");
  const auto copy_failed = pi::tui::copy_to_clipboard("x");
  check(!copy_failed && !copy_failed.error().message.empty(), "clipboard: 失败报错");
  pi::platform::unset_env("PITH_CLIPBOARD_CMD");

  pi::platform::set_env("PITH_CLIPBOARD_TEXT_CMD", "printf hi");
  const auto text = pi::tui::read_clipboard_text();
  check(text.has_value() && *text == "hi", "clipboard: 读取文本");
  pi::platform::unset_env("PITH_CLIPBOARD_TEXT_CMD");

  const auto png = dir / "one.png";
  {
    std::ofstream out(png, std::ios::binary);
    const char signature[] = "\x89PNG\r\n\x1a\n";
    out.write(signature, 8);
  }
  pi::platform::set_env("PITH_CLIPBOARD_IMAGE_CMD", ("cat '" + pi::fs::to_utf8(png) + "'").c_str());
  const auto image = pi::tui::read_clipboard_image();
  check(image.has_value() && image->mime == "image/png" && image->bytes.size() == 8,
        "clipboard: 读取图片");
  pi::platform::unset_env("PITH_CLIPBOARD_IMAGE_CMD");

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

void test_external_editor() {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("pith-editor-test-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  const auto script = dir / "editor.sh";
  {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\nprintf 'line1\nline2\n' > \"$1\"\n";
  }
  std::filesystem::permissions(script,
                               std::filesystem::perms::owner_exec |
                                   std::filesystem::perms::owner_read |
                                   std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);

  pi::platform::set_env("EDITOR", pi::fs::to_utf8(script));
  pi::platform::unset_env("VISUAL");
  const auto text = pi::tui::edit_externally("BASE");
  check(text && *text == "line1\nline2", "editor: 读取并保留换行");

  {
    std::ofstream out(script, std::ios::binary | std::ios::trunc);
    out << "#!/bin/sh\nexit 3\n";
  }
  const auto editor_failed = pi::tui::edit_externally("BASE");
  check(!editor_failed && editor_failed.error().message.find("3") != std::string::npos,
        "editor: 非零退出码");

  pi::platform::unset_env("EDITOR");
  pi::platform::unset_env("VISUAL");
  const auto editor_missing = pi::tui::edit_externally("BASE");
  check(!editor_missing &&
            editor_missing.error().message.find("VISUAL") != std::string::npos,
        "editor: 未配置编辑器");

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

struct StdFsGuard {
  std::filesystem::path path;
  ~StdFsGuard() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void test_keybindings() {
  using pi::tui::Key;
  using pi::tui::Keybindings;

  Keybindings defaults;
  check(defaults.matches("app.model.cycleForward", Key{Key::Kind::CtrlP, {}}), "keybind: ctrl+p");
  check(defaults.matches("tui.input.submit", Key{Key::Kind::Enter, {}}), "keybind: enter");
  check(defaults.matches("tui.input.newLine", Key{Key::Kind::CtrlOther, {}, 'j'}),
        "keybind: ctrl+j 换行");
  check(defaults.matches("tui.input.newLine", Key{Key::Kind::Enter, {}, 0, {}, pi::tui::kModShift}),
        "keybind: shift+enter 换行");
  check(defaults.matches("app.message.followUp", Key{Key::Kind::AltEnter, {}}),
        "keybind: alt+enter follow-up");
  check(defaults.matches("tui.altScreen.bottom", Key{Key::Kind::End, {}, 0, {}, pi::tui::kModCtrl}),
        "keybind: ctrl+end bottom");
  check(defaults.matches("tui.editor.historyPrevious", Key{Key::Kind::Up, {}}), "keybind: up");
  check(defaults.matches("tui.select.cancel", Key{Key::Kind::Escape, {}}), "keybind: esc cancel");
  check(!defaults.matches("tui.input.submit", Key{Key::Kind::Tab, {}}), "keybind: 不匹配");
  check(!defaults.matches("app.model.cycleForward", Key{Key::Kind::Char, "p"}),
        "keybind: 普通字符不可绑定");
  check(Keybindings::key_id(Key{Key::Kind::Char, "x"}).empty(), "keybind: char id");
  check(Keybindings::key_id(Key{Key::Kind::CtrlU, {}}) == "ctrl+u", "keybind: ctrl id");

  check(Keybindings::parse_binding("Ctrl+P") == "ctrl+p", "keybind: 解析大小写");
  check(Keybindings::parse_binding("pgup") == "pageup", "keybind: 解析 pgup");
  check(Keybindings::parse_binding("shift+tab") == "shift+tab", "keybind: 解析 shift+tab");
  check(Keybindings::parse_binding("alt+enter") == "alt+enter", "keybind: 解析 alt+enter");
  check(Keybindings::parse_binding("ctrl+shift+p") == "ctrl+shift+p",
        "keybind: 解析 ctrl+shift+p");
  check(Keybindings::parse_binding("alt+left") == "alt+left", "keybind: 解析 alt+left");
  check(Keybindings::parse_binding("shift+a") == "shift+a", "keybind: 解析 shift+字符");
  check(Keybindings::parse_binding("hyper+x").empty(), "keybind: 拒绝未知修饰");
  check(Keybindings::key_id(Key{Key::Kind::Tab, {}, 0, {}, pi::tui::kModShift}) == "shift+tab",
        "keybind: key id shift+tab");
  check(Keybindings::key_id(Key{Key::Kind::Char, "p", 0, {},
                                pi::tui::kModCtrl | pi::tui::kModShift}) == "ctrl+shift+p",
        "keybind: key id ctrl+shift+p");

  const auto dir = std::filesystem::temp_directory_path() /
                   ("pith-keybind-test-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  {
    std::ofstream out(dir / "keybindings.json", std::ios::binary);
    out << R"({"app.model.cycleForward":"ctrl+y","tui.input.submit":["enter","alt+enter"],"unknown.action":"ctrl+x"})";
  }
  std::vector<std::string> warnings;
  Keybindings custom = Keybindings::load(dir, {}, false, true, warnings);
  check(custom.matches("app.model.cycleForward", Key{Key::Kind::CtrlP, {}}) == false,
        "keybind: 覆盖后旧键失效");
  check(custom.matches("app.model.cycleForward", Key{Key::Kind::CtrlOther, {}, 'y'}),
        "keybind: ctrl+y 生效");
  check(custom.matches("app.model.cycleForward", Key{Key::Kind::Char, "y"}) == false,
        "keybind: 普通字符不匹配 ctrl");
  check(warnings.size() == 1, "keybind: 非法项警告");
  const auto entries = custom.entries();
  check(!entries.empty() && entries.front().first == "app.clear", "keybind: entries 排序");
  bool has_cycle = false;
  for (const auto& [action, keys] : entries) {
    if (action == "app.model.cycleForward" && keys.size() == 1 && keys[0] == "ctrl+y") {
      has_cycle = true;
    }
  }
  check(has_cycle, "keybind: entries 反映覆盖");

  {
    std::ofstream out(dir / "extra.json", std::ios::binary);
    out << R"({"app.clear":"ctrl+x"})";
  }
  check(custom.merge_file(dir / "extra.json", warnings).has_value(), "keybind: merge_file");
  check(custom.matches("app.clear", Key{Key::Kind::CtrlC, {}}) == false,
        "keybind: merge 覆盖 app.clear");
  check(custom.matches("app.clear", Key{Key::Kind::Char, "x"}) == false, "keybind: 字符仍不可绑定");

  StdFsGuard guard{dir};
}

void test_completion() {
  pi::context::Resources resources;
  resources.templates.push_back(
      pi::context::PromptTemplate{"review", "Review staged changes", "[focus]", "body", {}});
  resources.skills.push_back(pi::context::Skill{"pdf-tools", "Extract text from PDF", {}});
  resources.mcp_prompts.push_back(
      pi::context::McpPrompt{"fake",
                             "greet",
                             "mcp__fake__greet",
                             "Greet someone",
                             {pi::context::McpPromptArgument{"who", "person", true}}});
  const std::vector<std::string> files = {"README.md", "docs/guide.md", "src/", "src/agent/",
                                          "src/main.cpp"};

  auto slash = pi::tui::detect_completion("/mo", 3, resources, files);
  check(slash.has_value() && !slash->is_file, "completion: /mo 是命令");
  if (slash.has_value() && !slash->items.empty()) {
    check(slash->items.front().label == "/model", "completion: /mo 首选 /model");
  }

  auto all = pi::tui::detect_completion("/", 1, resources, files);
  check(all.has_value(), "completion: / 有命令");
  bool has_review = false;
  bool has_skill = false;
  bool has_mcp = false;
  if (all.has_value()) {
    for (const auto& item : all->items) {
      has_review = has_review || item.label == "/review";
      has_skill = has_skill || item.label == "/skill:pdf-tools";
      if (item.label == "/mcp__fake__greet") {
        has_mcp = item.description.find("<who>") != std::string::npos &&
                  item.description.find("[mcp:fake]") != std::string::npos;
      }
    }
  }
  check(has_review, "completion: 包含模板");
  check(has_skill, "completion: 包含 skill");
  check(has_mcp, "completion: 包含 MCP prompt 与参数提示");

  auto at = pi::tui::detect_completion("hello @RE", 9, resources, files);
  check(at.has_value() && at->is_file, "completion: @ 是文件");
  if (at.has_value() && !at->items.empty()) {
    check(at->items.front().value == "@README.md", "completion: @RE 命中 README");
    std::size_t cursor = 0;
    const std::string applied =
        pi::tui::apply_completion("hello @RE", 9, *at, at->items.front(), cursor);
    check(applied == "hello @README.md ", "completion: 文件补全后加空格");
    check(cursor == applied.size(), "completion: 光标在补全后");
  }

  auto nested = pi::tui::detect_completion("@src/", 5, resources, files);
  check(nested.has_value() && !nested->items.empty(), "completion: @src/ 列出子项");
  if (nested.has_value() && !nested->items.empty()) {
    check(nested->items.front().value == "@src/agent/", "completion: 目录优先");
  }

  auto directory = pi::tui::detect_completion("@src", 4, resources, files);
  check(directory.has_value() && !directory->items.empty(), "completion: @src 命中目录");
  if (directory.has_value() && !directory->items.empty()) {
    check(directory->items.front().value == "@src/", "completion: 目录首选");
    std::size_t cursor = 0;
    const std::string applied =
        pi::tui::apply_completion("@src", 4, *directory, directory->items.front(), cursor);
    check(applied == "@src/", "completion: 目录补全不加空格");
  }
}

void test_file_index() {
  namespace fs = std::filesystem;
  const fs::path dir =
      fs::temp_directory_path() /
      ("pi-tui-index-" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir / "src" / "agent");
  fs::create_directories(dir / ".git");
  fs::create_directories(dir / "build");
  std::FILE* file = std::fopen(pi::fs::to_utf8((dir / "README.md")).c_str(), "w");
  if (file != nullptr) {
    std::fputs("hi", file);
    std::fclose(file);
  }
  file = std::fopen(pi::fs::to_utf8((dir / "src" / "main.cpp")).c_str(), "w");
  if (file != nullptr) {
    std::fputs("int main(){}", file);
    std::fclose(file);
  }
  file = std::fopen(pi::fs::to_utf8((dir / ".git" / "config")).c_str(), "w");
  if (file != nullptr) {
    std::fputs("x", file);
    std::fclose(file);
  }
  file = std::fopen(pi::fs::to_utf8((dir / "build" / "out.o")).c_str(), "w");
  if (file != nullptr) {
    std::fputs("x", file);
    std::fclose(file);
  }

  const auto index = pi::tui::build_file_index(dir);
  auto contains = [&](std::string_view value) {
    return std::find(index.begin(), index.end(), value) != index.end();
  };
  check(contains("README.md"), "index: 包含普通文件");
  check(contains("src/"), "index: 包含目录");
  check(contains("src/main.cpp"), "index: 包含子文件");
  check(!contains(".git/"), "index: 跳过 .git");
  check(!contains("build/"), "index: 跳过 build");

  std::error_code ec;
  fs::remove_all(dir, ec);
}

void test_component_tree() {
  using pi::tui::SpacerComponent;
  using pi::tui::StackComponent;
  using pi::tui::TextComponent;

  StackComponent root;
  root.add(std::make_unique<TextComponent>("top"));
  root.add(std::make_unique<TextComponent>("hidden", false));
  root.add(std::make_unique<SpacerComponent>(2));
  auto nested = std::make_unique<StackComponent>();
  nested->add(std::make_unique<TextComponent>("nested-a"));
  nested->add(std::make_unique<TextComponent>("nested-b"));
  root.add(std::move(nested));
  root.add(std::make_unique<TextComponent>("bottom"));

  std::vector<std::string> lines;
  root.render(40, lines);
  check(lines.size() == 6, "component: 渲染行数");
  check(lines[0] == "top" && lines[1].empty() && lines[2].empty(), "component: spacer");
  check(lines[3] == "nested-a" && lines[4] == "nested-b" && lines[5] == "bottom",
        "component: 嵌套栈");
  check(root.size() == 5 && root.at(1) != nullptr && !root.at(1)->visible(),
        "component: visible 过滤");
}

void test_search() {
  const std::vector<std::string> lines = {
      "\x1b[31mhello\x1b[0m world",
      "你好 HELLO",
      "nothing here",
  };
  check(pi::tui::strip_ansi(lines[0]) == "hello world", "search: strip ansi");

  const auto matches = pi::tui::search_transcript(lines, "hello");
  check(matches.size() == 2, "search: 大小写不敏感匹配");
  if (matches.size() == 2) {
    check(matches[0].line == 0 && matches[0].start_col == 0 && matches[0].end_col == 5,
          "search: 第一处列坐标");
    check(matches[1].line == 1 && matches[1].start_col == 5 && matches[1].end_col == 10,
          "search: CJK 列坐标");
    check(matches[0].preview.find("hello world") != std::string::npos, "search: preview");
  }
  check(pi::tui::search_transcript(lines, "  ").empty(), "search: 空白 query");
  check(pi::tui::search_transcript(lines, "missing").empty(), "search: 无匹配");

  const std::string highlighted =
      pi::tui::highlight_ansi_span(lines[0], 0, 5, "\x1b[7m", "\x1b[27m");
  check(highlighted.find("\x1b[7m") != std::string::npos &&
            highlighted.find("\x1b[27m") != std::string::npos,
        "search: 高亮标记");
  check(pi::tui::strip_ansi(highlighted).find("hello world") != std::string::npos,
        "search: 高亮不破坏文本");
}

void test_format() {
  using pi::tui::format_duration;
  using pi::tui::format_short_count;
  using pi::tui::format_status_line;
  using pi::tui::format_tool_header;
  using pi::tui::StatusInfo;

  check(format_short_count(145) == "145", "format: 小数字");
  check(format_short_count(2300) == "2.3k", "format: k");
  check(format_short_count(1'000'000) == "1M", "format: M");
  check(format_duration(0.04) == "0.0s", "format: 秒");
  check(format_duration(61.2) == "1m01s", "format: 分钟");

  StatusInfo info;
  info.input_tokens = 2300;
  info.output_tokens = 45;
  info.cache_read_tokens = 3100;
  info.cache_write_tokens = 100;
  info.cache_hit_percent = 57.4;
  info.cost = 0.001;
  info.context_tokens = 570000;
  info.context_window = 1'000'000;
  info.queued_count = 2;
  info.provider = "deepseek";
  info.model = "deepseek-flash";
  info.thinking = "high";
  info.git_branch = "feature/status";
  const std::string line = format_status_line(info, 110);
  check(line.find("\u21912.3k") != std::string::npos, "status: input");
  check(line.find("\u219345") != std::string::npos, "status: output");
  check(line.find("R3.1k") != std::string::npos, "status: cache read");
  check(line.find("W100") != std::string::npos, "status: cache write");
  check(line.find("CH57.4%") != std::string::npos, "status: cache hit rate");
  check(line.find("57.0%/1M") != std::string::npos, "status: context %");
  check(line.find("$0.001") != std::string::npos, "status: cost");
  check(line.find("(auto)") != std::string::npos, "status: auto compact");
  check(line.find("\u21b32") != std::string::npos, "status: queued count");
  check(line.find("(deepseek) deepseek-flash \u2022 high \u2022 feature/status") !=
            std::string::npos,
        "status: git branch");
  check(line.find("\x1b[") == std::string::npos, "status: 默认不着色");

  StatusInfo warning = info;
  warning.context_tokens = 600'000;
  check(format_status_line(warning, 110, "\x1b[33m", "\x1b[31m").find("\x1b[33m") !=
            std::string::npos,
        "status: context warning 颜色");
  warning.context_tokens = 800'000;
  const std::string error_line = format_status_line(warning, 110, "\x1b[33m", "\x1b[31m");
  check(error_line.find("\x1b[31m") != std::string::npos, "status: context error 颜色");
  check(pi::tui::strip_ansi(error_line).find("80.0%/1M") != std::string::npos,
        "status: 着色不影响文本");

  StatusInfo sandboxed = info;
  sandboxed.sandbox = "workspace";
  check(format_status_line(sandboxed, 110).find("\u2022 workspace") != std::string::npos,
        "status: sandbox");

  const auto diff =
      pi::tui::format_diff_preview("--- a/f.txt\n+++ b/f.txt\n@@ -1 +1 @@\n-old\n+new\n", 10);
  check(diff.size() == 3 && diff[0] == "@@ -1 +1 @@" && diff[1] == "-old" && diff[2] == "+new",
        "format: diff 预览去掉 header");
  const auto limited =
      pi::tui::format_diff_preview("--- a\n+++ b\n@@ -1 +1 @@\n-a\n+b\n-c\n+d\n", 2);
  check(limited.size() == 3 && limited.back().find("more diff lines") != std::string::npos,
        "format: diff 截断提示");

  check(format_tool_header("bash", pi::provider::Json{{"command", "pwd"}}) == "$ pwd",
        "tool: bash");
  check(format_tool_header("read", pi::provider::Json{{"path", "a.txt"}}) == "read a.txt",
        "tool: read");
  check(format_tool_header("grep", pi::provider::Json{{"pattern", "foo"}, {"path", "src"}}) ==
            "grep foo in src",
        "tool: grep");
}

void test_cache_notice() {
  using pi::provider::Json;
  const Json message =
      Json{{"role", "assistant"},
           {"provider", "deepseek"},
           {"model", "deepseek-flash"},
           {"usage", Json{{"input", 1'000}, {"cacheRead", 9'000}, {"cacheWrite", 0}}}};
  const auto sample = pi::tui::cache_usage_sample(message);
  check(sample.has_value(), "cache notice: 解析 assistant usage");
  if (sample) {
    check(sample->prompt_tokens == 10'000, "cache notice: prompt tokens");
    check(sample->cache_read_tokens == 9'000, "cache notice: cache read");
  }
  check(!pi::tui::cache_usage_sample(Json{{"role", "user"}}).has_value(),
        "cache notice: 忽略非 assistant");

  const pi::tui::CacheUsageSample previous{"deepseek", "deepseek-flash", 10'000, 9'000};
  const auto notice = pi::tui::cache_miss_notice(
      previous, {"deepseek", "deepseek-flash", 10'000, 500});
  check(notice.has_value(), "cache notice: 命中率骤降触发");
  if (notice) {
    check(notice->find("cache miss") != std::string::npos, "cache notice: 文案");
    check(notice->find("90%") != std::string::npos, "cache notice: 原命中率");
  }
  check(!pi::tui::cache_miss_notice(previous, {"other", "deepseek-flash", 10'000, 500})
             .has_value(),
        "cache notice: 模型切换不提示");
  check(!pi::tui::cache_miss_notice(previous, {"deepseek", "deepseek-flash", 10'000, 4'000})
             .has_value(),
        "cache notice: 命中率正常下降不提示");
  check(!pi::tui::cache_miss_notice(previous, {"deepseek", "deepseek-flash", 1'000, 0})
             .has_value(),
        "cache notice: prompt 规模缩小不提示");
}

void test_terminal_protocol() {
  const std::string status =
      pi::tui::osc_status({"working", "", "Installing updates", "pith"});
  check(status.starts_with("\x1b]7501;") && status.ends_with("\x1b\\"),
        "protocol: status OSC 7501");
  check(status.find("state=working") != std::string::npos &&
            status.find("app=pith") != std::string::npos &&
            status.find("msg=SW5zdGFsbGluZyB1cGRhdGVz") != std::string::npos,
        "protocol: status body");
  check(pi::tui::osc_status_clear().find("state=clear") != std::string::npos,
        "protocol: status clear");
  check(pi::tui::osc_status({"unknown", "", "", "pith"}).empty(),
        "protocol: 未知状态拒绝");

  const std::string token = "dummy-token-replace-me";
  const std::vector<std::string> nvim_argv{
      "nvim", "-S", "/home/user/.local/state/nvim/sessions/8f2c1d.vim"};
  const std::string resume = pi::tui::osc_resume(token, 74877, 1795543200, nvim_argv);
  check(resume.starts_with("\x1b]7577;") && resume.ends_with("\x1b\\"),
        "protocol: resume OSC 7577");
  check(resume.find(
            "argv=bnZpbQ==,LVM=,L2hvbWUvdXNlci8ubG9jYWwvc3RhdGUvbnZpbS9zZXNzaW9ucy84ZjJjMWQudmlt") !=
            std::string::npos,
        "protocol: resume argv base64");
  check(resume.find("mac=9dbb99bfb856749a87563839d7ce9062818d78cf25909db93f309e0cd3b1909b") !=
            std::string::npos,
        "protocol: resume mac 对拍");
  const std::string clear = pi::tui::osc_resume_clear(token, 74877, 1795543200);
  check(clear.find("clear=1") != std::string::npos, "protocol: resume clear body");
  check(clear.find("mac=c30603369f98fef581a4098be889175b0c74f0641e49f8b25f4326cb38f97c93") !=
            std::string::npos,
        "protocol: resume clear mac 对拍");

  check(pi::tui::osc_resume("short", 1, 1, {"pith"}).empty(),
        "protocol: 非法 token 拒绝");
  check(pi::tui::osc_resume(token, 1, 1, {"-bad"}).empty(),
        "protocol: 非法 argv 拒绝");
  check(pi::tui::osc_resume(token, 1, 1, {"pith"}, "relative/path").empty(),
        "protocol: 相对 cwd 拒绝");

  pi::platform::set_env("PITH_PROGRAM_STATUS", "1");
  check(pi::tui::program_status_enabled(), "protocol: 状态开关开启");
  pi::platform::set_env("PITH_PROGRAM_STATUS", "0");
  check(!pi::tui::program_status_enabled(), "protocol: 状态开关关闭");
  pi::platform::unset_env("PITH_PROGRAM_STATUS");

  pi::platform::set_env("OSC7577_TOKEN", token);
  const auto parsed = pi::tui::resume_token();
  check(parsed && *parsed == token, "protocol: 读取 OSC7577 token");
  pi::platform::set_env("OSC7577_TOKEN", "short");
  check(!pi::tui::resume_token().has_value(), "protocol: 非法 token 忽略");
  pi::platform::unset_env("OSC7577_TOKEN");
}

void test_resume_command() {
  pi::config::Options options;
  const auto default_agent = pi::config::default_agent_dir();
  const auto default_sessions = pi::config::default_session_dir();
  options.agent_dir = default_agent;
  options.session_dir = default_sessions;

  const auto plain = pi::tui::build_resume_argv(
      options, "sess-1", default_sessions / "proj" / "2026_sess-1.jsonl");
  check(!plain.empty() && plain[0] == "pith", "resume argv: 程序名");
  check(std::find(plain.begin(), plain.end(), "--session") != plain.end() &&
            std::find(plain.begin(), plain.end(), "sess-1") != plain.end(),
        "resume argv: 默认目录用 session id");
  check(std::find(plain.begin(), plain.end(), "--agent-dir") == plain.end(),
        "resume argv: 默认 agent dir 省略");

  options.tool_allow = {"read", "grep"};
  options.no_builtin_tools = true;
  options.load_extensions = false;
  options.mcp_enabled = false;
  options.project_trust_set = true;
  options.project_trusted = false;
  const auto restricted = pi::tui::build_resume_argv(
      options, "sess-1", default_sessions / "proj" / "2026_sess-1.jsonl");
  const auto has = [&](const std::string& flag) {
    return std::find(restricted.begin(), restricted.end(), flag) != restricted.end();
  };
  check(has("--tools") && has("read,grep"), "resume argv: 工具白名单");
  check(has("--no-builtin-tools"), "resume argv: 关闭内置工具");
  check(has("--no-extensions"), "resume argv: 关闭扩展");
  check(has("--no-mcp"), "resume argv: 关闭 MCP");
  check(has("--no-approve"), "resume argv: 项目不信任");

  const auto external = pi::tui::build_resume_argv(
      options, "sess-1", std::filesystem::path{"/tmp/external/session.jsonl"});
  check(std::find(external.begin(), external.end(), "/tmp/external/session.jsonl") !=
            external.end(),
        "resume argv: 外部会话用绝对路径");
}

} // namespace

void test_tool_view() {
  pi::tui::LastToolOutput block;
  block.valid = true;
  block.start_line = 5;
  block.line_count = 2;
  block.collapsed_lines = {"c1", "c2"};
  const auto paint = [](std::string_view text, pi::tui::ToolLineStyle) {
    return std::string{text};
  };
  const auto collapsed = pi::tui::render_tool_block(block, false, paint);
  check(collapsed.size() == 2 && collapsed[0] == "c1", "tool_view: 折叠行");

  std::vector<pi::tui::LastToolOutput> blocks{block};
  check(pi::tui::find_tool_block_at(blocks, 5) == 0, "tool_view: 命中块");
  check(pi::tui::find_tool_block_at(blocks, 7) == static_cast<std::size_t>(-1),
        "tool_view: 未命中");

  pi::tui::ToolView view;
  view.last().text = "same";
  view.blocks().push_back(block);
  view.blocks().back().text = "same";
  view.sync_last();
  check(view.last().start_line == 5, "tool_view: sync_last");
  view.trim_prefix(3);
  check(view.blocks()[0].start_line == 2, "tool_view: trim_prefix");
}

void test_plugin_ui_model() {
  pi::tui::PluginUiState select;
  select.active = true;
  select.select = true;
  select.items = {{"a", "A"}, {"b", "B"}, {"c", "C"}};
  auto decision = pi::tui::apply_plugin_ui_key(select, Key{Key::Kind::Up, {}});
  check(decision.kind == pi::tui::PluginUiDecision::Kind::None && select.selected == 2,
        "plugin ui: 向上循环");
  decision = pi::tui::apply_plugin_ui_key(select, Key{Key::Kind::Down, {}});
  check(select.selected == 0, "plugin ui: 向下循环");
  decision = pi::tui::apply_plugin_ui_key(select, Key{Key::Kind::Enter, {}});
  check(decision.kind == pi::tui::PluginUiDecision::Kind::Submit && decision.value == "a",
        "plugin ui: 选择提交");
  decision = pi::tui::apply_plugin_ui_key(select, Key{Key::Kind::Escape, {}});
  check(decision.kind == pi::tui::PluginUiDecision::Kind::Cancel, "plugin ui: 选择取消");

  pi::tui::PluginUiState multi;
  multi.active = true;
  multi.select = true;
  multi.multiple = true;
  multi.items = {{"a", "A"}, {"b", "B"}};
  multi.visible = multi.items;
  pi::tui::apply_plugin_ui_key(multi, Key{Key::Kind::Char, " "});
  pi::tui::apply_plugin_ui_key(multi, Key{Key::Kind::Down, {}});
  pi::tui::apply_plugin_ui_key(multi, Key{Key::Kind::Char, " "});
  decision = pi::tui::apply_plugin_ui_key(multi, Key{Key::Kind::Enter, {}});
  check(decision.kind == pi::tui::PluginUiDecision::Kind::Submit && decision.multiple &&
            decision.values.size() == 2 && decision.values[0] == "a",
        "plugin ui: 多选提交");

  pi::tui::PluginUiState search;
  search.active = true;
  search.select = true;
  search.search = true;
  search.items = {{"alpha", "Alpha"}, {"beta", "Beta"}};
  search.visible = search.items;
  pi::tui::apply_plugin_ui_key(search, Key{Key::Kind::Char, "b"});
  check(search.visible.size() == 1 && search.visible[0].value == "beta",
        "plugin ui: 搜索过滤");
  decision = pi::tui::apply_plugin_ui_key(search, Key{Key::Kind::Enter, {}});
  check(decision.value == "beta", "plugin ui: 搜索提交");

  pi::tui::PluginUiState input;
  input.active = true;
  pi::tui::apply_plugin_ui_key(input, Key{Key::Kind::Char, "a"});
  pi::tui::apply_plugin_ui_key(input, Key{Key::Kind::Char, "b"});
  pi::tui::apply_plugin_ui_key(input, Key{Key::Kind::Backspace, {}});
  check(input.input == "a", "plugin ui: 输入/退格");
  pi::tui::apply_plugin_ui_key(input, Key{Key::Kind::CtrlU, {}});
  pi::tui::apply_plugin_ui_key(input, Key{Key::Kind::Char, "x"});
  decision = pi::tui::apply_plugin_ui_key(input, Key{Key::Kind::Enter, {}});
  check(decision.kind == pi::tui::PluginUiDecision::Kind::Submit && decision.value == "x",
        "plugin ui: 输入提交");
}

void test_transcript_model() {
  std::vector<std::string> lines;
  std::string pending;
  std::vector<std::size_t> prompts;
  std::size_t tool_start = 0;
  pi::tui::append_transcript(lines, pending, "a\r\nb\npart", 10, prompts, tool_start);
  check(lines.size() == 2 && lines[0] == "a" && lines[1] == "b", "transcript: 按行追加");
  check(pending == "part", "transcript: 保留未完成行");

  pending.clear();
  lines.clear();
  prompts = {1, 3};
  tool_start = 4;
  pi::tui::append_transcript(lines, pending, "0\n1\n2\n3\n4\n5\n", 3, prompts, tool_start);
  check(lines.size() == 3 && lines[0] == "3", "transcript: 头部裁剪");
  check(prompts[0] == 0 && prompts[1] == 0, "transcript: prompt 行平移");
  check(tool_start == 1, "transcript: 工具流起始行平移");

  std::size_t offset = 0;
  pi::tui::clamp_scroll(offset, 5, 2);
  check(offset == 2, "transcript: 滚动上限");
  pi::tui::clamp_scroll(offset, -10, 2);
  check(offset == 0, "transcript: 滚动下限");

  pi::tui::TranscriptModel model;
  std::size_t model_tool_start = 0;
  model.append("x\ny\n", 10, model_tool_start);
  model.mark_prompt();
  check(model.lines().size() == 2 && model.prompt_lines().size() == 1 &&
            model.prompt_lines()[0] == 2,
        "transcript: model 追加与 prompt 标记");
  model.scroll(10);
  check(model.scroll_offset() == 2, "transcript: model 滚动");

  pi::tui::TranscriptModel viewport_model;
  std::size_t viewport_tool = 0;
  viewport_model.append("0\n1\n2\n3\n4\n", 100, viewport_tool);
  viewport_model.set_viewport(3);
  check(viewport_model.total_rows() == 5 && viewport_model.viewport_start() == 2,
        "transcript: viewport 起始行");
  check(viewport_model.row_at(2) == "2", "transcript: row_at 命中");
  check(viewport_model.row_at(5).empty(), "transcript: row_at 越界");
  viewport_model.scroll_to_line(0, 3);
  check(viewport_model.viewport_start() == 0, "transcript: scroll_to_line 顶部");
  viewport_model.append("pending", 100, viewport_tool);
  check(viewport_model.row_at(5) == "pending", "transcript: row_at pending 行");
}

void test_picker_helpers() {
  std::size_t selected = 0;  pi::tui::move_selection(selected, 3, -1);
  check(selected == 2, "pickers: 循环到末尾");
  pi::tui::move_selection(selected, 3, 1);
  check(selected == 0, "pickers: 循环到开头");

  pi::tui::SessionPicker sessions;
  sessions.all_items.push_back({"/tmp/a.jsonl", "Alpha"});
  sessions.all_items.push_back({"/tmp/b.jsonl", "beta"});
  sessions.query = "alp";
  pi::tui::update_session_filter(sessions);
  check(sessions.items.size() == 1 && sessions.items[0].name == "Alpha",
        "pickers: 会话过滤");

  sessions.query.clear();
  sessions.sort_by_name = true;
  pi::tui::update_session_filter(sessions);
  check(sessions.items.size() == 2 && sessions.items[0].name == "Alpha",
        "pickers: 会话按名称排序");

  pi::tui::TreePicker tree;
  tree.filter = pi::tui::TreePicker::Filter::NoTools;
  tree.all_items.push_back({"u1", 0, "user", true, false, true});
  tree.all_items.push_back({"t1", 1, "tool", false, true, false});
  tree.all_items.push_back({"a1", 1, "assistant", false, false, false});
  pi::tui::update_tree_filter(tree);
  check(tree.items.size() == 2 && tree.items[1].id == "a1", "pickers: 树过滤工具");
  tree.collapsed.insert("u1");
  pi::tui::rebuild_tree_visible(tree);
  check(tree.items.size() == 1 && tree.items[0].id == "u1", "pickers: 树折叠子节点");
}

void test_picker_manager() {
  pi::tui::PickerManager manager;
  pi::provider::ModelInfo first;
  first.id = "m1";
  first.provider = "p1";
  pi::provider::ModelInfo second;
  second.id = "m2";
  second.provider = "p2";
  manager.open_model({&first, &second}, second);
  check(manager.model.active && manager.model.selected == 1, "picker: open model 选中当前模型");
  check(manager.selected_model() == &second, "picker: selected_model");
  check(!manager.session.active && !manager.login.active, "picker: close_others");

  manager.open_session({{"/tmp/a.jsonl", "a"}}, "/tmp/a.jsonl");
  check(manager.session.active && manager.session.selected == 0, "picker: open session");

  manager.open_settings({pi::tui::SettingItem{"k", "label", {"a", "b"}, 1}});
  check(manager.settings.active && manager.settings.items.size() == 1, "picker: open settings");
  const auto cycle = manager.cycle_setting(true);
  check(cycle && cycle->first == "k" && cycle->second == "a", "picker: cycle_setting 回绕");

  manager.open_scoped_models({pi::tui::ScopedModelItem{&first, true}}, first);
  check(manager.scoped_models.active && manager.scoped_models.selected == 0,
        "picker: open scoped models");
  check(manager.selected_scoped_model() != nullptr && manager.selected_scoped_model()->enabled,
        "picker: selected scoped model");
  manager.toggle_scoped_model();
  check(!manager.selected_scoped_model()->enabled, "picker: toggle scoped model");

  manager.open_login({"p1", "p2"}, "p2");
  check(manager.login.active && manager.login.selected == 1, "picker: open login");

  const auto dir = std::filesystem::temp_directory_path() /
                   ("pith-picker-test-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  const auto current = dir / "current.jsonl";
  const auto target = dir / "target.jsonl";
  {
    // Windows 上仍被 Session 打开的文件无法删除；先让其析构。
    auto current_session = pi::session::Session::create(current, "/tmp");
    auto target_session = pi::session::Session::create(target, "/tmp");
    (void)current_session;
    (void)target_session;
  }
  manager.open_session({{current, "current"}, {target, "target"}}, current);
  manager.session.selected = 1;
  const auto first_delete = manager.delete_selected_session(current);
  check(first_delete && *first_delete == pi::tui::PickerManager::DeleteSessionResult::NeedsConfirm,
        "picker: 删除需要二次确认");
  check(std::filesystem::exists(target), "picker: 首次不删除");
  const auto second_delete = manager.delete_selected_session(current);
  check(second_delete && *second_delete == pi::tui::PickerManager::DeleteSessionResult::Deleted,
        "picker: 二次确认删除");
  check(!std::filesystem::exists(target), "picker: 文件已删除");

  manager.open_session({{current, "current"}}, current);
  const auto renamed = manager.rename_selected_session("renamed");
  check(renamed.has_value(), "picker: 重命名成功");
  check(pi::session::Session::read_session_name(current).value_or("") == "renamed",
        "picker: 重命名写入 session_info");
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

void test_app_helpers() {
  const std::string timestamp = pi::tui::detail::local_timestamp();
  check(timestamp.size() == 15 && timestamp[8] == '-', "helpers: 本地时间格式");
  check(pi::tui::detail::one_line("a\nb\tc") == "a b c", "helpers: one_line");
  check(pi::tui::detail::trim_copy("  x  ") == "x", "helpers: trim");
  check(pi::tui::detail::lower_copy("AbC") == "abc", "helpers: lower");
  check(pi::tui::detail::is_thinking_level("high"), "helpers: thinking level");
  check(!pi::tui::detail::is_thinking_level("nope"), "helpers: 非法 thinking level");
  check(pi::tui::detail::provider_effort("xhigh") == "max", "helpers: effort 映射");
}

void test_plugin_panel() {
  pi::plugin::PluginDiscovery discovery;
  pi::plugin::PluginManifest manifest;
  manifest.name = "demo";
  manifest.version = "1.0.0";
  manifest.command = "demo";
  manifest.capabilities = {"tool"};
  manifest.tools.push_back(pi::plugin::PluginToolSpec{"echo", "Echo", pi::Json::object()});
  discovery.plugins.push_back(manifest);

  pi::plugin::TrustStore trust;
  std::vector<pi::plugin::PluginHookRecord> hooks;
  hooks.push_back(pi::plugin::PluginHookRecord{"tool_call", "demo", "rewrite",
                                               {"arguments"}, "echo", 4200});
  auto lines = pi::tui::build_plugin_panel(discovery, trust, hooks);
  bool header = false;
  bool unsigned_warn = false;
  bool meta = false;
  bool hook_line = false;
  for (const auto& line : lines) {
    if (line.text.find("插件（1）") != std::string::npos) {
      header = line.tone == pi::tui::PanelTone::Accent;
    }
    if (line.text.find("signature=unsigned") != std::string::npos) {
      unsigned_warn = line.tone == pi::tui::PanelTone::Warning;
    }
    if (line.text.find("capabilities=tool") != std::string::npos &&
        line.text.find("tools=echo") != std::string::npos) {
      meta = line.tone == pi::tui::PanelTone::Dim;
    }
    if (line.text.find("tool_call demo rewrite [arguments]") != std::string::npos &&
        line.text.find("4ms") != std::string::npos) {
      hook_line = true;
    }
  }
  check(header && unsigned_warn && meta && hook_line, "panel: 基础渲染");

  discovery.plugins.front().command.clear();
  discovery.plugins.front().library = "/tmp/demo.so";
  discovery.plugins.front().sha256 = std::string(64, '0');
  discovery.warnings.push_back("bad manifest");
  lines = pi::tui::build_plugin_panel(discovery, trust, {});
  bool native_error = false;
  bool warning_error = false;
  for (const auto& line : lines) {
    if (line.text.find("[native]") != std::string::npos &&
        line.text.find("signature=unsigned") != std::string::npos) {
      native_error = line.tone == pi::tui::PanelTone::Error;
    }
    if (line.text.find("error: bad manifest") != std::string::npos) {
      warning_error = line.tone == pi::tui::PanelTone::Error;
    }
  }
  check(native_error && warning_error, "panel: native 未签名与清单错误");
}

void test_git_branch() {
  namespace fs = std::filesystem;
  const fs::path base =
      fs::temp_directory_path() /
      ("pith-git-branch-" + pi::session::generate_entry_id());
  const auto write = [](const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
  };

  write(base / "repo" / ".git" / "HEAD", "ref: refs/heads/feature/status\n");
  fs::create_directories(base / "repo" / "src");
  check(pi::tui::detect_git_branch(base / "repo" / "src") == "feature/status",
        "git: 从子目录找到分支");

  write(base / "repo" / ".git" / "HEAD",
        "0123456789abcdef0123456789abcdef01234567\n");
  check(pi::tui::detect_git_branch(base / "repo") == "0123456", "git: detached 短 hash");

  write(base / "wt" / ".git-worktrees" / "wt" / "HEAD", "ref: refs/heads/worktree\n");
  write(base / "wt" / ".git", "gitdir: .git-worktrees/wt\n");
  check(pi::tui::detect_git_branch(base / "wt") == "worktree", "git: worktree .git 文件");

  fs::create_directories(base / "plain");
  check(pi::tui::detect_git_branch(base / "plain").empty(), "git: 非仓库返回空");

  std::error_code ec;
  fs::remove_all(base, ec);
}

int main() {
  test_plugin_panel();
  test_picker_manager();
  test_tool_view();
  test_transcript_model();
  test_picker_helpers();
  test_app_helpers();
  test_editor_basic();
  test_editor_utf8();
  test_editor_words();
  test_editor_history();
  test_editor_multiline();
  test_editor_paste_markers();
  test_terminal_image();
  test_editor_undo_yank();
  test_key_parser();
  test_markdown();
  test_theme();
  test_keybindings();
#if !defined(_WIN32)
  test_external_editor();
  test_clipboard();
#endif
  test_output_format();
  test_completion();
  test_file_index();
  test_format();
  test_git_branch();
  test_component_tree();
  test_search();
  test_cache_notice();
  test_terminal_protocol();
  test_resume_command();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("tui: all checks passed");
  return 0;
}
