#include "tool_api/sandbox.hpp"
#include "base/fs.hpp"

#include "platform/fsutil.hpp"
#include "platform/sandbox.hpp"

#include <string>
#include <system_error>

namespace pi::tool {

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
    return "工作区沙箱根路径无效: " + pi::fs::to_utf8(config.root) + " (" + ec.message() + ")";
  }
  const std::filesystem::path target = std::filesystem::weakly_canonical(path, ec);
  if (ec) {
    return "无法解析写入路径: " + pi::fs::to_utf8(path) + " (" + ec.message() + ")";
  }
  if (!platform::path_is_within(root, target)) {
    return "路径不在工作区沙箱内: " + pi::fs::to_utf8(target) +
           "（workspace: " + pi::fs::to_utf8(root) + "）";
  }
  return std::nullopt;
}

std::string sandbox_backend_name(const SandboxConfig& config) {
  if (!sandbox_enabled(config)) {
    return "none";
  }
  return platform::write_sandbox_backend();
}

std::string sandbox_exec_profile(const SandboxConfig& config) {
  if (!sandbox_enabled(config)) {
    return {};
  }
  return platform::write_sandbox_profile(config.root);
}

Result<void> apply_bash_sandbox(const SandboxConfig& config) {
  if (!sandbox_enabled(config)) {
    return {};
  }
  return platform::apply_write_sandbox(config.root);
}

Result<std::filesystem::path> ensure_sandbox_temp_dir(const SandboxConfig& config) {
  if (!sandbox_enabled(config)) {
    return std::filesystem::path{};
  }
  std::error_code ec;
  const std::filesystem::path root = std::filesystem::weakly_canonical(config.root, ec);
  if (ec) {
    return fail("工作区沙箱根路径无效: " + pi::fs::to_utf8(config.root));
  }
  const std::filesystem::path temp = root / ".pith-tmp";
  std::filesystem::create_directories(temp, ec);
  if (ec) {
    return fail("无法创建 sandbox 临时目录 " + pi::fs::to_utf8(temp) + ": " + ec.message());
  }
  return temp;
}

} // namespace pi::tool
