#pragma once

// 目录遍历 + .gitignore 过滤。find / grep 共用。
//
// 规则来自每一层目录下的 `.gitignore`，按出现顺序求值，后出现的覆盖前面的；
// 支持 `!` 反选、`/` 锚定、尾部 `/` 仅目录，以及 glob 的 `*` `**` 等。
// 默认跳过 `.git` 目录，包含隐藏文件（与 fd --hidden 一致）。

#include "tool/glob.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pi::tool {

class IgnoreRules {
public:
  void add_file(const std::filesystem::path& file, std::string_view base);
  void add_line(std::string_view line, std::string_view base);

  // relative_path 为相对遍历根的 POSIX 路径。
  [[nodiscard]] bool ignored(std::string_view relative_path, bool is_directory) const;
  [[nodiscard]] bool empty() const noexcept { return rules_.empty(); }

private:
  struct Rule {
    std::string base;
    Glob glob;
    bool negated = false;
    bool dir_only = false;
    bool anchored = false;
  };

  std::vector<Rule> rules_;
};

struct WalkOptions {
  bool respect_gitignore = true;
  bool skip_git_dir = true;
};

// 深度优先遍历 root（root 必须是目录）。
// visit 返回 false 停止遍历；abort 置位时立即停止。
// 返回 false 表示被中止。
[[nodiscard]] bool walk_tree(
    const std::filesystem::path& root,
    const std::function<bool(const std::filesystem::path& relative_path, bool is_directory)>& visit,
    const WalkOptions& options = {}, const std::atomic_bool* abort = nullptr);

} // namespace pi::tool
