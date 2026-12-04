#include "base/cpp_features.hpp"
#include "base/error.hpp"
#include "base/fs.hpp"
#include "base/glob.hpp"
#include "base/image.hpp"
#include "base/json.hpp"
#include "base/tool_spec.hpp"
#include "platform/process.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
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
  // std::generator / std::move_only_function 在部分 C++23 工具链（如 Apple
  // libc++）尚未提供，项目源码也未依赖它们；仅在可用时校验版本，避免
  // macOS 的 C++23 回退构建被误判为失败。
#if PITH_HAS_GENERATOR
  static_assert(__cpp_lib_generator >= 202207L, "std::generator 版本不匹配");
#endif
#if PITH_HAS_MOVE_ONLY_FUNCTION
  static_assert(__cpp_lib_move_only_function >= 202110L, "std::move_only_function 版本不匹配");
#endif

  check(pi::base::glob_match("read*", "read_file"), "base: glob match");
  check(!pi::base::glob_match("read", "write"), "base: glob mismatch");

  // 路径与 UTF-8 边界：中文/空格/空串往返。
  const std::string utf8_path = "目录/文件 名.txt";
  check(pi::fs::to_utf8(pi::fs::from_utf8(utf8_path)) == utf8_path,
        "base: path UTF-8 往返");
  check(pi::fs::to_generic_utf8(pi::fs::from_utf8("a/b/c")) == "a/b/c",
        "base: generic UTF-8");
  check(pi::fs::from_utf8("").empty(), "base: 空路径");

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

  // 子进程环境清洗：凭据类变量移除，普通变量保留。
  pi::platform::set_env("DEEPSEEK_API_KEY", "secret");
  pi::platform::set_env("PITH_TEST_PLAIN", "keep");
  pi::platform::scrub_sensitive_env();
  check(!pi::platform::get_env("DEEPSEEK_API_KEY").has_value(), "base: scrub 移除 API key");
  check(pi::platform::get_env("PITH_TEST_PLAIN").has_value(), "base: scrub 保留普通变量");
  pi::platform::unset_env("PITH_TEST_PLAIN");

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("base: all checks passed");
  return 0;
}
