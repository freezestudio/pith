#include "base/sse.hpp"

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

std::vector<pi::sse::Event> parse_all(std::string_view input, std::size_t chunk = 0) {
  std::vector<pi::sse::Event> out;
  pi::sse::Parser p;
  auto cb = [&](pi::sse::Event&& ev) { out.push_back(std::move(ev)); };

  if (chunk == 0 || chunk >= input.size()) {
    p.feed(input, cb);
    return out;
  }
  for (std::size_t i = 0; i < input.size(); i += chunk) {
    p.feed(input.substr(i, chunk), cb);
  }
  return out;
}

void test_basic() {
  const auto evs = parse_all("data: hello\n\n");
  check(evs.size() == 1, "basic: one event");
  check(evs[0].data == "hello", "basic: data");
  check(evs[0].event == "message", "basic: default event");
}

void test_multiline() {
  const auto evs = parse_all("event: delta\ndata: a\ndata: b\n\n");
  check(evs.size() == 1, "multi: one event");
  check(evs[0].event == "delta", "multi: event name");
  check(evs[0].data == "a\nb", "multi: data joined by newline");
}

void test_crlf() {
  const auto evs = parse_all("data: x\r\n\r\n");
  check(evs.size() == 1 && evs[0].data == "x", "crlf");
}

void test_fragment() {
  const auto evs = parse_all("data: split\n\n", 3);
  check(evs.size() == 1 && evs[0].data == "split", "fragment feed");
}

void test_comment_and_keepalive() {
  const auto evs = parse_all(": ping\n\n\ndata: real\n\n");
  check(evs.size() == 1, "comment ignored");
  check(evs[0].data == "real", "comment: payload intact");
}

void test_retry() {
  const auto evs = parse_all("retry: 1500\ndata: z\n\n");
  check(evs.size() == 1 && evs[0].retry_ms == 1500, "retry");
}

void test_done() {
  const auto evs = parse_all("data: [DONE]\n\n");
  check(evs.size() == 1 && evs[0].is_done(), "done marker");
}

void test_no_trailing_blank() {
  const auto evs = parse_all("data: open");
  check(evs.empty(), "incomplete block must not emit");
}

} // namespace

int main() {
  test_basic();
  test_multiline();
  test_crlf();
  test_fragment();
  test_comment_and_keepalive();
  test_retry();
  test_done();
  test_no_trailing_blank();

  if (g_failures == 0) {
    std::puts("sse: all tests passed");
    return 0;
  }
  std::fprintf(stderr, "sse: %d failure(s)\n", g_failures);
  return 1;
}
