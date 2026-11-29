#include "tool_api/sandbox.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <system_error>
#include <vector>

#if defined(__APPLE__)
#include <unistd.h>
#elif defined(__linux__)
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#if __has_include(<linux/landlock.h>)
#include <linux/landlock.h>
#endif

#ifndef SYS_landlock_create_ruleset
#define SYS_landlock_create_ruleset 444
#endif
#ifndef SYS_landlock_add_rule
#define SYS_landlock_add_rule 445
#endif
#ifndef SYS_landlock_restrict_self
#define SYS_landlock_restrict_self 446
#endif
#ifndef LANDLOCK_CREATE_RULESET_VERSION
#define LANDLOCK_CREATE_RULESET_VERSION (1U << 0)
#endif
#ifndef LANDLOCK_RULE_PATH_BENEATH
#define LANDLOCK_RULE_PATH_BENEATH 1
#endif
#ifndef LANDLOCK_ACCESS_FS_WRITE_FILE
#define LANDLOCK_ACCESS_FS_WRITE_FILE (1ULL << 1)
#define LANDLOCK_ACCESS_FS_REMOVE_DIR (1ULL << 4)
#define LANDLOCK_ACCESS_FS_REMOVE_FILE (1ULL << 5)
#define LANDLOCK_ACCESS_FS_MAKE_CHAR (1ULL << 6)
#define LANDLOCK_ACCESS_FS_MAKE_DIR (1ULL << 7)
#define LANDLOCK_ACCESS_FS_MAKE_REG (1ULL << 8)
#define LANDLOCK_ACCESS_FS_MAKE_SOCK (1ULL << 9)
#define LANDLOCK_ACCESS_FS_MAKE_FIFO (1ULL << 10)
#define LANDLOCK_ACCESS_FS_MAKE_BLOCK (1ULL << 11)
#define LANDLOCK_ACCESS_FS_MAKE_SYM (1ULL << 12)
#define LANDLOCK_ACCESS_FS_REFER (1ULL << 13)
#define LANDLOCK_ACCESS_FS_TRUNCATE (1ULL << 14)
#endif

#if !__has_include(<linux/landlock.h>)
struct landlock_ruleset_attr {
  std::uint64_t handled_access_fs;
};
struct landlock_path_beneath_attr {
  std::uint64_t allowed_access;
  std::int32_t parent_fd;
} __attribute__((packed));
#endif
#endif

namespace pi::tool {

namespace {

#if defined(__APPLE__) || defined(_WIN32)
bool path_starts_with_ci(const std::filesystem::path& root, const std::filesystem::path& path) {
  std::string root_text = root.native();
  std::string path_text = path.native();
  std::transform(root_text.begin(), root_text.end(), root_text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  std::transform(path_text.begin(), path_text.end(), path_text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (root_text == "/") {
    return path_text.starts_with("/");
  }
  if (!path_text.starts_with(root_text)) {
    return false;
  }
  return path_text.size() == root_text.size() || path_text[root_text.size()] == '/';
}
#else
bool path_starts_with(const std::filesystem::path& root, const std::filesystem::path& path) {
  if (root == "/") {
    return true;
  }
  auto root_it = root.begin();
  auto path_it = path.begin();
  for (; root_it != root.end(); ++root_it, ++path_it) {
    if (path_it == path.end() || *root_it != *path_it) {
      return false;
    }
  }
  return true;
}
#endif

} // namespace

bool sandbox_enabled(const SandboxConfig& config) noexcept {
  return config.workspace_only && !config.root.empty();
}

std::optional<std::string> check_write_path(const std::filesystem::path& path,
                                            const SandboxConfig& config) {
  if (!sandbox_enabled(config)) {
    return std::nullopt;
  }
  std::error_code ec;
  const std::filesystem::path root = std::filesystem::weakly_canonical(config.root, ec);
  if (ec) {
    return "工作区沙箱根路径无效: " + config.root.native() + " (" + ec.message() + ")";
  }
  const std::filesystem::path target = std::filesystem::weakly_canonical(path, ec);
  if (ec) {
    return "无法解析写入路径: " + path.native() + " (" + ec.message() + ")";
  }
#if defined(__APPLE__) || defined(_WIN32)
  const bool inside = path_starts_with_ci(root, target);
#else
  const bool inside = path_starts_with(root, target);
#endif
  if (!inside) {
    return "路径不在工作区沙箱内: " + target.native() + "（workspace: " + root.native() + "）";
  }
  return std::nullopt;
}

std::string sandbox_backend_name(const SandboxConfig& config) {
  if (!sandbox_enabled(config)) {
    return "none";
  }
#if defined(__APPLE__)
  return ::access("/usr/bin/sandbox-exec", X_OK) == 0 ? "sandbox-exec" : "unavailable";
#elif defined(__linux__)
  const long abi = ::syscall(SYS_landlock_create_ruleset, nullptr, 0,
                             static_cast<std::uint32_t>(LANDLOCK_CREATE_RULESET_VERSION));
  return abi >= 1 ? "landlock" : "unavailable";
#else
  return "unavailable";
#endif
}

std::string sandbox_exec_profile(const SandboxConfig& config) {
#if defined(__APPLE__)
  if (!sandbox_enabled(config)) {
    return {};
  }
  std::error_code ec;
  const std::filesystem::path root = std::filesystem::weakly_canonical(config.root, ec);
  std::string path = ec ? config.root.native() : root.native();
  std::string escaped;
  escaped.reserve(path.size());
  for (char c : path) {
    if (c == '\\' || c == '"') {
      escaped.push_back('\\');
    }
    escaped.push_back(c);
  }
  return "(version 1)\n"
         "(allow default)\n"
         "(deny file-write*)\n"
         "(allow file-write* (subpath \"" +
         escaped +
         "\") (literal \"/dev/null\") (literal \"/dev/stdout\") "
         "(literal \"/dev/stderr\") (literal \"/dev/tty\"))";
#else
  (void)config;
  return {};
#endif
}

Result<void> apply_bash_sandbox(const SandboxConfig& config) {
#if defined(__linux__)
  if (!sandbox_enabled(config)) {
    return {};
  }
  const long abi = ::syscall(SYS_landlock_create_ruleset, nullptr, 0,
                             static_cast<std::uint32_t>(LANDLOCK_CREATE_RULESET_VERSION));
  if (abi < 1) {
    return fail("当前内核不支持 landlock（需要 Linux 5.13+）");
  }
  std::uint64_t access = LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_REMOVE_DIR |
                         LANDLOCK_ACCESS_FS_REMOVE_FILE | LANDLOCK_ACCESS_FS_MAKE_CHAR |
                         LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG |
                         LANDLOCK_ACCESS_FS_MAKE_SOCK | LANDLOCK_ACCESS_FS_MAKE_FIFO |
                         LANDLOCK_ACCESS_FS_MAKE_BLOCK | LANDLOCK_ACCESS_FS_MAKE_SYM;
  if (abi >= 2) {
    access |= LANDLOCK_ACCESS_FS_REFER;
  }
  if (abi >= 3) {
    access |= LANDLOCK_ACCESS_FS_TRUNCATE;
  }

  landlock_ruleset_attr ruleset{};
  ruleset.handled_access_fs = access;
  const int ruleset_fd =
      static_cast<int>(::syscall(SYS_landlock_create_ruleset, &ruleset, sizeof(ruleset), 0));
  if (ruleset_fd < 0) {
    return fail(std::string{"创建 landlock ruleset 失败: "} + std::strerror(errno));
  }

  const auto add_rule = [&](const std::filesystem::path& path, std::uint64_t allowed) -> bool {
    const int path_fd = ::open(path.c_str(), O_PATH | O_CLOEXEC);
    if (path_fd < 0) {
      return false;
    }
    landlock_path_beneath_attr rule{};
    rule.allowed_access = allowed;
    rule.parent_fd = path_fd;
    const int ret = static_cast<int>(
        ::syscall(SYS_landlock_add_rule, ruleset_fd, LANDLOCK_RULE_PATH_BENEATH, &rule, 0));
    ::close(path_fd);
    return ret == 0;
  };

  std::error_code ec;
  const std::filesystem::path root = std::filesystem::weakly_canonical(config.root, ec);
  if (ec || !add_rule(root, access)) {
    ::close(ruleset_fd);
    return fail("landlock 无法添加工作区规则");
  }
  // 只放行具体字符设备；/dev/shm 等可写 tmpfs 不能整棵放行。
  // 文件规则不能带 MAKE_*/REMOVE_DIR/REFER 等目录语义权限。
  std::uint64_t device_access = LANDLOCK_ACCESS_FS_WRITE_FILE;
  if (abi >= 3) {
    device_access |= LANDLOCK_ACCESS_FS_TRUNCATE;
  }
  for (const char* device : {"/dev/null", "/dev/zero", "/dev/full", "/dev/random",
                             "/dev/urandom", "/dev/tty"}) {
    std::error_code dev_ec;
    if (std::filesystem::exists(device, dev_ec)) {
      (void)add_rule(device, device_access);
    }
  }

  if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
    ::close(ruleset_fd);
    return fail(std::string{"prctl(NO_NEW_PRIVS) 失败: "} + std::strerror(errno));
  }
  if (::syscall(SYS_landlock_restrict_self, ruleset_fd, 0) != 0) {
    ::close(ruleset_fd);
    return fail(std::string{"landlock_restrict_self 失败: "} + std::strerror(errno));
  }
  ::close(ruleset_fd);
  return {};
#elif defined(__APPLE__)
  if (!sandbox_enabled(config)) {
    return {};
  }
  return {};
#else
  if (!sandbox_enabled(config)) {
    return {};
  }
  return fail("当前平台没有可用的 bash 沙箱后端");
#endif
}

Result<std::filesystem::path> ensure_sandbox_temp_dir(const SandboxConfig& config) {
  if (!sandbox_enabled(config)) {
    return std::filesystem::path{};
  }
  std::error_code ec;
  const std::filesystem::path root = std::filesystem::weakly_canonical(config.root, ec);
  if (ec) {
    return fail("工作区沙箱根路径无效: " + config.root.native());
  }
  const std::filesystem::path temp = root / ".pith-tmp";
  std::filesystem::create_directories(temp, ec);
  if (ec) {
    return fail("无法创建 sandbox 临时目录 " + temp.native() + ": " + ec.message());
  }
  return temp;
}

} // namespace pi::tool
