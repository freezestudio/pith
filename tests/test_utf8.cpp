#include "util/utf8.hpp"

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

void test_ascii() {
  check(pi::utf8::display_width("abc") == 3, "ascii width");
  check(pi::utf8::codepoint_count("abc") == 3, "ascii count");
}

void test_cjk() {
  // 中文：2 个字 × 2 列
  check(pi::utf8::display_width("中文") == 4, "cjk width");
  check(pi::utf8::codepoint_count("中文") == 2, "cjk count");
  check(pi::utf8::display_width("a中b") == 4, "mixed width");
}

void test_fullwidth() {
  // 全角 Ａ
  check(pi::utf8::display_width("Ａ") == 2, "fullwidth latin");
  // 全角标点
  check(pi::utf8::display_width("，。") == 4, "fullwidth punctuation");
}

void test_combining() {
  // e + U+0301
  check(pi::utf8::display_width("e\xCC\x81") == 1, "combining mark zero width");
}

void test_emoji() {
  // 🤖 U+1F916
  check(pi::utf8::display_width("\xF0\x9F\xA4\x96") == 2, "emoji width");
  check(pi::utf8::codepoint_count("\xF0\x9F\xA4\x96") == 1, "emoji count");
}

void test_invalid() {
  // 孤立的续字节
  check(pi::utf8::codepoint_count("\x80") == 1, "invalid byte count");
  check(pi::utf8::display_width("\x80") == 1, "invalid byte width is replacement");
}

void test_hangul() {
  // 한
  check(pi::utf8::display_width("\xED\x95\x9C") == 2, "hangul width");
}

void test_navigation() {
  const std::string_view text = "a\xE4\xBD\xA0z"; // a 你 z
  check(pi::utf8::prev_codepoint(text, 0) == 0, "prev at start");
  check(pi::utf8::prev_codepoint(text, 4) == 1, "prev skips multibyte start");
  check(pi::utf8::prev_codepoint(text, 1) == 0, "prev ascii");
  check(pi::utf8::next_codepoint(text, 0) == 1, "next ascii");
  check(pi::utf8::next_codepoint(text, 1) == 4, "next multibyte");
  check(pi::utf8::next_codepoint(text, 4) == 5, "next last");
  check(pi::utf8::next_codepoint(text, 5) == 5, "next at end");
}

} // namespace

int main() {
  test_ascii();
  test_cjk();
  test_fullwidth();
  test_combining();
  test_emoji();
  test_invalid();
  test_hangul();
  test_navigation();

  if (g_failures == 0) {
    std::puts("utf8: all tests passed");
    return 0;
  }
  std::fprintf(stderr, "utf8: %d failure(s)\n", g_failures);
  return 1;
}
