#pragma once

// Windows AppContainer 工作区沙箱（实验后端）。
//
// 通过 AppContainer SID + 工作区 ACL 限制子进程写入：工作区内允许读写，
// 工作区外写入由 OS 拒绝。POSIX 上 available() 返回 false。

#include "base/error.hpp"

#include <filesystem>
#include <memory>
#include <vector>

namespace pi::platform {

[[nodiscard]] bool appcontainer_available();

class AppContainer {
public:
  ~AppContainer();
  AppContainer(AppContainer&& other) noexcept;
  AppContainer& operator=(AppContainer&& other) noexcept;
  AppContainer(const AppContainer&) = delete;
  AppContainer& operator=(const AppContainer&) = delete;

  // 创建/获取 Pith 的 AppContainer profile，并给 workspace 追加 AppContainer
  // SID 的读写 ACE（含继承）。
  [[nodiscard]] static Result<std::unique_ptr<AppContainer>>
  create(const std::filesystem::path& workspace,
         const std::vector<std::filesystem::path>& read_paths = {});

  // 删除当前用户的 AppContainer profile（不影响已运行进程）。
  [[nodiscard]] static bool remove_profile();

  // 从 workspace ACL 移除 AppContainer SID 的授权（保留 profile）。
  [[nodiscard]] static bool revoke_workspace_access(const std::filesystem::path& workspace);

  [[nodiscard]] void* sid() const noexcept;
  [[nodiscard]] void* capabilities() const noexcept; // SID_AND_ATTRIBUTES*
  [[nodiscard]] unsigned capability_count() const noexcept;

private:
  AppContainer();
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace pi::platform
