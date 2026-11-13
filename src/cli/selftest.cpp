#include "cli/run.hpp"

#include "async/runtime.hpp"
#include "util/sse.hpp"
#include "util/utf8.hpp"

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

namespace ex = stdexec;

namespace pi::cli {

int run_selftest() {
  std::puts("pi_cpp skeleton");
  std::printf("C++ standard: %ld\n", __cplusplus);

  // 1) 显示宽度（TUI 地基）
  std::printf("width(\"a中b🤖\") = %zu\n", pi::utf8::display_width("a中b\360\237\244\226"));

  // 2) SSE 分帧（provider 地基）
  pi::sse::Parser parser;
  int events = 0;
  parser.feed("event: delta\ndata: {\"x\":1}\n\ndata: [DONE]\n\n", [&](pi::sse::Event&& ev) {
    ++events;
    std::printf("sse[%d] event=%s data=%s done=%d\n", events, ev.event.c_str(), ev.data.c_str(),
                static_cast<int>(ev.is_done()));
  });

  // 3) stdexec：在池上并行执行，再汇总
  pi::async::Runtime rt(4);
  auto work =
      ex::starts_on(rt.scheduler(), ex::just(20) | ex::then([](int n) {
                                      std::this_thread::sleep_for(std::chrono::milliseconds(n));
                                      return n * 2;
                                    }));
  auto [value] = ex::sync_wait(std::move(work)).value();
  std::printf("stdexec sync_wait = %d\n", value);

  // 4) 动态数量并行 map
  const std::vector<int> input{1, 2, 3, 4};
  auto squares = rt.parallel_map(input, [](const int& x) { return x * x; });
  std::printf("parallel_map:");
  for (int v : squares) {
    std::printf(" %d", v);
  }
  std::printf("\n");

  return 0;
}

} // namespace pi::cli
