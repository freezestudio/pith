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

// 规则来源。嵌套 git 仓库只隔离 git 规则，.ignore/.fdignore 仍然生效。
enum class IgnoreSource { GitIgnore, GitExclude, IgnoreFile, FdIgnore };

class IgnoreRules {
public:
  void add_file(const std::filesystem::path& file, std::string_view base,
                IgnoreSource source = IgnoreSource::GitIgnore);
  // 祖先目录（遍历根之上）的忽略文件。prefix 为遍历根相对该祖先的路径，
  // 例如根为 /repo/src 时，/repo/.gitignore 的 prefix 是 "src"。
  void add_ancestor_file(const std::filesystem::path& file, std::string_view prefix,
                         IgnoreSource source = IgnoreSource::GitIgnore);
  void add_line(std::string_view line, std::string_view base,
                IgnoreSource source = IgnoreSource::GitIgnore);

  // relative_path 为相对遍历根的 POSIX 路径。
  [[nodiscard]] bool ignored(std::string_view relative_path, bool is_directory) const;
  [[nodiscard]] bool empty() const noexcept { return rules_.empty(); }

  // 进入嵌套 git 仓库时移除外层仓库的 git 规则（保留 .ignore/.fdignore）。
  void remove_git_rules();

private:
  struct Rule {
    std::string base;
    // 非空表示规则来自遍历根的祖先目录；sub 需先拼上该前缀。
    std::string ancestor_prefix;
    Glob glob;
    IgnoreSource source = IgnoreSource::GitIgnore;
    bool negated = false;
    bool dir_only = false;
    bool anchored = false;
  };

  void add_file_impl(const std::filesystem::path& file, std::string_view base,
                     std::string_view ancestor_prefix, IgnoreSource source);
  void add_line_impl(std::string_view line, std::string_view base,
                     std::string_view ancestor_prefix, IgnoreSource source);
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
