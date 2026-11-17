#include "auth/auth.hpp"

#include "session/store.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pith-auth-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void write_file(const std::filesystem::path& path, std::string_view content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void test_resolve() {
  TempDir dir;
  setenv("PITH_AUTH_TEST_KEY", "env-secret", 1);
  write_file(dir.path / "auth.json", R"json({
    "literal": {"type": "api_key", "key": "literal-secret"},
    "env": {"type": "api_key", "key": "$PITH_AUTH_TEST_KEY"},
    "braced": {"type": "api_key", "key": "${PITH_AUTH_TEST_KEY}"},
    "dollar": {"type": "api_key", "key": "$$literal"},
    "plain": "plain-secret",
    "oauth": {"type": "oauth", "access": "oauth-secret", "expires": 9999999999999},
    "expired": {"type": "oauth", "access": "old", "expires": 1},
    "empty": {"type": "api_key", "key": ""}
  })json");

  check(pi::auth::resolve_auth_key(dir.path, "literal").value_or("") == "literal-secret",
        "auth: literal");
  check(pi::auth::resolve_auth_key(dir.path, "env").value_or("") == "env-secret", "auth: $ENV");
  check(pi::auth::resolve_auth_key(dir.path, "braced").value_or("") == "env-secret", "auth: ${ENV}");
  check(pi::auth::resolve_auth_key(dir.path, "dollar").value_or("") == "$literal", "auth: $$");
  check(pi::auth::resolve_auth_key(dir.path, "plain").value_or("") == "plain-secret", "auth: plain");
  check(pi::auth::resolve_auth_key(dir.path, "oauth").value_or("") == "oauth-secret", "auth: oauth");
  check(!pi::auth::resolve_auth_key(dir.path, "expired").has_value(), "auth: expired oauth");
  check(!pi::auth::resolve_auth_key(dir.path, "empty").has_value(), "auth: empty");
  check(!pi::auth::resolve_auth_key(dir.path, "missing").has_value(), "auth: missing");
  unsetenv("PITH_AUTH_TEST_KEY");
}

} // namespace

int main() {
  test_resolve();
  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("auth: all checks passed");
  return 0;
}
