#include "base/cpp_features.hpp"
#include "base/error.hpp"
#include "base/glob.hpp"
#include "base/image.hpp"
#include "base/json.hpp"
#include "base/tool_spec.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

} // namespace

int main() {
  // 项目基线要求 C++23 的这批能力；C++26 专用能力不在此断言。
  static_assert(PITH_HAS_EXPECTED, "需要 std::expected");
  static_assert(PITH_HAS_FORMAT, "需要 std::format");
  static_assert(PITH_HAS_SPAN, "需要 std::span");
  static_assert(PITH_HAS_RANGES, "需要 std::ranges");
  static_assert(PITH_HAS_JTHREAD, "需要 std::jthread");
  static_assert(PITH_HAS_GENERATOR, "需要 std::generator");
  static_assert(PITH_HAS_MOVE_ONLY_FUNCTION, "需要 std::move_only_function");

  check(pi::base::glob_match("read*", "read_file"), "base: glob match");
  check(!pi::base::glob_match("read", "write"), "base: glob mismatch");

  pi::Json object = pi::Json::object();
  object["ok"] = true;
  check(object.value("ok", false), "base: json");

  pi::ToolSpec spec;
  spec.name = "read";
  spec.description = "read a file";
  check(spec.parameters.is_object(), "base: tool spec 默认 schema");

  const pi::Result<int> ok = 42;
  check(ok.has_value() && *ok == 42, "base: Result ok");
  const pi::Result<int> bad = pi::fail("boom");
  check(!bad.has_value() && bad.error().message == "boom", "base: Result error");

  const std::array<std::byte, 3> bytes{std::byte{'a'}, std::byte{'b'}, std::byte{'c'}};
  check(pi::base::base64_encode(std::span<const std::byte>{bytes}) == "YWJj",
        "base: span base64");

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("base: all checks passed");
  return 0;
}
