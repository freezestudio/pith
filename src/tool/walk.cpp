#include "tool/walk.hpp"

#include <algorithm>
#include <fstream>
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

bool run_walk(const std::filesystem::path& dir, const std::filesystem::path& relative,
              IgnoreRules rules, const WalkOptions& options, const Visit& visit,
              const std::atomic_bool* abort, WalkState& state) {
  if (abort != nullptr && abort->load()) {
    state.aborted = true;
    return false;
  }

  if (options.respect_gitignore) {
    std::error_code ec;
    const auto ignore_file = dir / ".gitignore";
    if (std::filesystem::is_regular_file(ignore_file, ec) && !ec) {
      rules.add_file(ignore_file, relative.generic_string());
    }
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
        return a.path().filename().native() < b.path().filename().native();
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
    const std::string relative_text = child_relative.generic_string();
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

void IgnoreRules::add_file(const std::filesystem::path& file, std::string_view base) {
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
    add_line(line, base);
    if (end == text.size()) {
      break;
    }
    start = end + 1;
  }
}

void IgnoreRules::add_line(std::string_view line, std::string_view base) {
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
    std::string_view sub = relative_path;
    if (!rule.base.empty()) {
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

bool walk_tree(
    const std::filesystem::path& root,
    const std::function<bool(const std::filesystem::path& relative_path, bool is_directory)>& visit,
    const WalkOptions& options, const std::atomic_bool* abort) {
  WalkState state;
  run_walk(root, std::filesystem::path{}, IgnoreRules{}, options, visit, abort, state);
  return !state.aborted;
}

} // namespace pi::tool
