#include "tool/walk.hpp"

#include "base/fs.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace pi::tool {

namespace {

constexpr std::size_t kMaxIgnoreFileBytes = 1024 * 1024;

std::string trim_right_spaces(std::string_view line) {
  std::size_t end = line.size();
  while (end > 0 && line[end - 1] == ' ') {
    --end;
  }
  return std::string{line.substr(0, end)};
}

std::string_view basename_of(std::string_view path) {
  const auto slash = path.rfind('/');
  return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

struct WalkState {
  bool stopped = false;
  bool aborted = false;
};

using Visit = std::function<bool(const std::filesystem::path&, bool)>;

bool has_git_entry(const std::filesystem::path& dir) {
  std::error_code ec;
  return std::filesystem::exists(dir / ".git", ec) && !ec;
}

std::optional<std::filesystem::path> find_repo_root(const std::filesystem::path& root) {
  std::filesystem::path current = root;
  for (;;) {
    if (has_git_entry(current)) {
      return current;
    }
    const std::filesystem::path parent = current.parent_path();
    if (parent.empty() || parent == current) {
      return std::nullopt;
    }
    current = parent;
  }
}

struct IgnoreFile {
  const char* name;
  IgnoreSource source;
};

// 同一目录内的优先级：.gitignore < .ignore < .fdignore（后者覆盖前者）。
constexpr std::array<IgnoreFile, 3> kIgnoreFiles{{
    {".gitignore", IgnoreSource::GitIgnore},
    {".ignore", IgnoreSource::IgnoreFile},
    {".fdignore", IgnoreSource::FdIgnore},
}};

void add_regular_file(IgnoreRules& rules, const std::filesystem::path& file,
                      std::string_view base, std::string_view ancestor_prefix,
                      IgnoreSource source) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec) || ec) {
    return;
  }
  if (ancestor_prefix.empty()) {
    rules.add_file(file, base, source);
  } else {
    rules.add_ancestor_file(file, ancestor_prefix, source);
  }
}

// 加载目录自身的忽略文件，以及该目录为仓库根时的 .git/info/exclude。
void load_dir_ignores(IgnoreRules& rules, const std::filesystem::path& dir,
                      const std::filesystem::path& relative) {
  const std::string base = pi::fs::to_generic_utf8(relative);
  for (const auto& file : kIgnoreFiles) {
    add_regular_file(rules, dir / file.name, base, {}, file.source);
  }
  if (has_git_entry(dir)) {
    add_regular_file(rules, dir / ".git" / "info" / "exclude", base, {},
                     IgnoreSource::GitExclude);
  }
}

bool is_within(const std::filesystem::path& child, const std::filesystem::path& ancestor) {
  const auto relative = child.lexically_relative(ancestor);
  return !relative.empty() && *relative.begin() != "..";
}

// 祖先规则：info/exclude → 每层 .gitignore → .ignore → .fdignore。
// .gitignore 只在最近 git 仓库根及其下生效；.ignore/.fdignore 按 fd 语义
// 可以跨仓库边界继续向上。
void load_ancestor_ignores(IgnoreRules& rules, const std::filesystem::path& root,
                           const std::optional<std::filesystem::path>& repo_root) {
  std::vector<std::pair<std::filesystem::path, std::string>> dirs;
  std::filesystem::path current = root;
  for (;;) {
    const std::filesystem::path parent = current.parent_path();
    if (parent.empty() || parent == current) {
      break;
    }
    const auto prefix = root.lexically_relative(parent);
    if (!prefix.empty()) {
      dirs.emplace_back(parent, pi::fs::to_generic_string(prefix));
    }
    current = parent;
  }
  std::reverse(dirs.begin(), dirs.end());

  const bool git_rules_enabled = !repo_root.has_value() || *repo_root != root;
  if (repo_root.has_value() && *repo_root != root) {
    const auto prefix = root.lexically_relative(*repo_root);
    if (!prefix.empty()) {
    add_regular_file(rules, *repo_root / ".git" / "info" / "exclude", {},
                     pi::fs::to_generic_string(prefix), IgnoreSource::GitExclude);
    }
  }

  for (const auto& [dir, prefix] : dirs) {
    const bool git_rules = git_rules_enabled &&
                           (!repo_root.has_value() || is_within(dir, *repo_root));
    if (git_rules) {
      add_regular_file(rules, dir / ".gitignore", {}, prefix, IgnoreSource::GitIgnore);
    }
    add_regular_file(rules, dir / ".ignore", {}, prefix, IgnoreSource::IgnoreFile);
    add_regular_file(rules, dir / ".fdignore", {}, prefix, IgnoreSource::FdIgnore);
  }
}

bool run_walk(const std::filesystem::path& dir, const std::filesystem::path& relative,
              IgnoreRules rules, const WalkOptions& options, const Visit& visit,
              const std::atomic_bool* abort, WalkState& state) {
  if (abort != nullptr && abort->load()) {
    state.aborted = true;
    return false;
  }

  if (options.respect_gitignore) {
    // 嵌套仓库边界：只隔离外层仓库的 git 规则，.ignore/.fdignore 保留。
    if (!relative.empty() && has_git_entry(dir)) {
      rules.remove_git_rules();
    }
    load_dir_ignores(rules, dir, relative);
  }

  std::vector<std::filesystem::directory_entry> entries;
  std::error_code ec;
  std::filesystem::directory_iterator it(
      dir, std::filesystem::directory_options::skip_permission_denied, ec);
  const std::filesystem::directory_iterator end;
  while (!ec && it != end) {
    entries.push_back(*it);
    it.increment(ec);
  }
  if (ec) {
    // 无法读取目录：当作空目录，继续遍历其它分支。
    return true;
  }

  std::sort(
      entries.begin(), entries.end(),
      [](const std::filesystem::directory_entry& a, const std::filesystem::directory_entry& b) {
        return pi::fs::to_utf8(a.path().filename()) < pi::fs::to_utf8(b.path().filename());
      });

  for (const auto& entry : entries) {
    if (abort != nullptr && abort->load()) {
      state.aborted = true;
      return false;
    }

    const auto name = entry.path().filename();
    if (options.skip_git_dir && name == ".git") {
      continue;
    }

    std::error_code status_ec;
    const auto status = entry.symlink_status(status_ec);
    if (status_ec) {
      continue;
    }
    const bool is_symlink = std::filesystem::is_symlink(status);
    const bool is_dir = std::filesystem::is_directory(status);

    const auto child_relative = relative / name;
    const std::string relative_text = pi::fs::to_generic_utf8(child_relative);
    if (options.respect_gitignore && rules.ignored(relative_text, is_dir)) {
      continue;
    }

    if (!visit(child_relative, is_dir)) {
      state.stopped = true;
      return false;
    }

    // 不跟随目录符号链接，避免环与越界遍历（与 fd 默认一致）。
    if (is_dir && !is_symlink) {
      if (!run_walk(entry.path(), child_relative, rules, options, visit, abort, state)) {
        return false;
      }
    }
  }
  return true;
}

} // namespace

void IgnoreRules::add_file(const std::filesystem::path& file, std::string_view base,
                           IgnoreSource source) {
  add_file_impl(file, base, {}, source);
}

void IgnoreRules::add_ancestor_file(const std::filesystem::path& file,
                                    std::string_view prefix, IgnoreSource source) {
  add_file_impl(file, {}, prefix, source);
}

void IgnoreRules::add_file_impl(const std::filesystem::path& file, std::string_view base,
                                std::string_view ancestor_prefix, IgnoreSource source) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(file, ec);
  if (ec || size > kMaxIgnoreFileBytes) {
    return;
  }

  std::ifstream in(file, std::ios::binary);
  if (!in) {
    return;
  }
  std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};

  std::size_t start = 0;
  while (start <= text.size()) {
    auto end = text.find('\n', start);
    if (end == std::string::npos) {
      end = text.size();
    }
    std::string_view line{text.data() + start, end - start};
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    add_line_impl(line, base, ancestor_prefix, source);
    if (end == text.size()) {
      break;
    }
    start = end + 1;
  }
}

void IgnoreRules::add_line(std::string_view line, std::string_view base,
                           IgnoreSource source) {
  add_line_impl(line, base, {}, source);
}

void IgnoreRules::add_line_impl(std::string_view line, std::string_view base,
                                std::string_view ancestor_prefix, IgnoreSource source) {
  if (line.empty()) {
    return;
  }

  // 转义的前导 '#' / '!' 是字面量。
  if (line.size() >= 2 && line[0] == '\\' && (line[1] == '#' || line[1] == '!')) {
    line.remove_prefix(1);
  } else {
    if (line[0] == '#') {
      return;
    }
  }

  std::string pattern = trim_right_spaces(line);
  if (pattern.empty()) {
    return;
  }

  Rule rule;
  rule.base = std::string{base};
  rule.ancestor_prefix = std::string{ancestor_prefix};
  rule.source = source;

  std::string_view view = pattern;
  if (!view.empty() && view[0] == '!') {
    rule.negated = true;
    view.remove_prefix(1);
  }
  if (!view.empty() && view[0] == '/') {
    rule.anchored = true;
    view.remove_prefix(1);
  }
  if (!view.empty() && view.back() == '/') {
    rule.dir_only = true;
    view.remove_suffix(1);
  }
  if (view.empty()) {
    return;
  }

  if (view.find('/') != std::string_view::npos) {
    rule.anchored = true;
  }

  rule.glob = Glob{view};

  // 去掉 base 末尾的 '/' 便于比较。
  while (!rule.base.empty() && rule.base.back() == '/') {
    rule.base.pop_back();
  }
  rules_.push_back(std::move(rule));
}

bool IgnoreRules::ignored(std::string_view relative_path, bool is_directory) const {
  bool result = false;
  for (const auto& rule : rules_) {
    std::string composed;
    std::string_view sub = relative_path;
    if (!rule.ancestor_prefix.empty()) {
      composed = rule.ancestor_prefix;
      if (!relative_path.empty()) {
        composed.push_back('/');
        composed.append(relative_path);
      }
      sub = composed;
    } else if (!rule.base.empty()) {
      if (sub.size() <= rule.base.size() || sub.compare(0, rule.base.size(), rule.base) != 0 ||
          sub[rule.base.size()] != '/') {
        continue;
      }
      sub.remove_prefix(rule.base.size() + 1);
    }
    if (rule.dir_only && !is_directory) {
      continue;
    }

    const bool match = rule.anchored ? rule.glob.matches(sub) : rule.glob.matches(basename_of(sub));
    if (match) {
      result = !rule.negated;
    }
  }
  return result;
}

void IgnoreRules::remove_git_rules() {
  rules_.erase(std::remove_if(rules_.begin(), rules_.end(),
                              [](const Rule& rule) {
                                return rule.source == IgnoreSource::GitIgnore ||
                                       rule.source == IgnoreSource::GitExclude;
                              }),
               rules_.end());
}

bool walk_tree(
    const std::filesystem::path& root,
    const std::function<bool(const std::filesystem::path& relative_path, bool is_directory)>& visit,
    const WalkOptions& options, const std::atomic_bool* abort) {
  IgnoreRules rules;
  if (options.respect_gitignore) {
    load_ancestor_ignores(rules, root, find_repo_root(root));
  }
  WalkState state;
  run_walk(root, std::filesystem::path{}, std::move(rules), options, visit, abort, state);
  return !state.aborted;
}

} // namespace pi::tool
