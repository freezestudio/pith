#include "tui/completion.hpp"
#include "base/fs.hpp"

#include <algorithm>
#include <cctype>
#include <system_error>
#include <utility>

namespace pi::tui {

namespace {

std::string lower(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool is_subsequence(std::string_view text, std::string_view query) {
  std::size_t i = 0;
  for (char c : text) {
    if (i < query.size() && c == query[i]) {
      ++i;
    }
  }
  return i == query.size();
}

// 0 前缀、1 包含、2 模糊子序列、-1 不匹配。
int match_score(std::string_view text, std::string_view query) {
  if (query.empty()) {
    return 0;
  }
  const std::string haystack = lower(text);
  const std::string needle = lower(query);
  if (haystack.rfind(needle, 0) == 0) {
    return 0;
  }
  if (haystack.find(needle) != std::string::npos) {
    return 1;
  }
  if (is_subsequence(haystack, needle)) {
    return 2;
  }
  return -1;
}

std::size_t depth_of(std::string_view path) {
  while (!path.empty() && path.back() == '/') {
    path.remove_suffix(1);
  }
  return static_cast<std::size_t>(std::count(path.begin(), path.end(), '/'));
}

std::string_view basename_of(std::string_view path) {
  while (!path.empty() && path.back() == '/') {
    path.remove_suffix(1);
  }
  const std::size_t slash = path.rfind('/');
  return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

bool skip_component(std::string_view name) {
  if (name == ".git" || name == "node_modules" || name == "build" || name == ".cache" ||
      name == "dist" || name == "target" || name == ".venv" || name == "__pycache__" ||
      name == ".next" || name == "coverage" || name == ".DS_Store" || name == "CMakeFiles" ||
      name == "cmake-build-debug" || name == "cmake-build-release") {
    return true;
  }
  return name.rfind("build-", 0) == 0;
}

std::vector<CompletionItem> filter_commands(const std::vector<CompletionItem>& all,
                                            std::string_view query) {
  struct Scored {
    CompletionItem item;
    int score = 0;
    std::size_t order = 0;
  };
  std::vector<Scored> scored;
  for (std::size_t i = 0; i < all.size(); ++i) {
    const auto& item = all[i];
    std::string name = item.label;
    if (!name.empty() && name.front() == '/') {
      name.erase(name.begin());
    }
    int score = match_score(name, query);
    if (score < 0 && name.rfind("skill:", 0) == 0) {
      score = match_score(std::string_view{name}.substr(6), query);
    }
    if (score >= 0) {
      scored.push_back(Scored{item, score, i});
    }
  }
  std::stable_sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) {
    if (a.score != b.score) {
      return a.score < b.score;
    }
    return a.order < b.order;
  });
  std::vector<CompletionItem> out;
  for (auto& entry : scored) {
    out.push_back(std::move(entry.item));
  }
  return out;
}

std::vector<CompletionItem> filter_files(const std::vector<std::string>& files,
                                         std::string_view raw_query) {
  std::string query = lower(raw_query);
  std::replace(query.begin(), query.end(), '\\', '/');
  const bool nested = query.find('/') != std::string::npos;

  struct Scored {
    std::string path;
    int score = 0;
    std::size_t depth = 0;
  };
  std::vector<Scored> scored;
  for (const auto& path : files) {
    const std::string name = lower(basename_of(path));
    int score = -1;
    if (query.empty()) {
      std::string_view without_slash = path;
      while (!without_slash.empty() && without_slash.back() == '/') {
        without_slash.remove_suffix(1);
      }
      if (without_slash.find('/') == std::string_view::npos) {
        score = (!path.empty() && path.back() == '/') ? 0 : 1;
      }
    } else if (nested && query.back() == '/' && path.rfind(query, 0) == 0) {
      std::string_view rest{path.data() + query.size(), path.size() - query.size()};
      while (!rest.empty() && rest.back() == '/') {
        rest.remove_suffix(1);
      }
      if (!rest.empty() && rest.find('/') == std::string_view::npos) {
        score = 0;
      }
    } else {
      const std::string lowered = lower(path);
      if (nested && lowered.rfind(query, 0) == 0) {
        score = 0;
      } else if (name.rfind(query, 0) == 0) {
        score = 1;
      } else if (name.find(query) != std::string::npos) {
        score = 2;
      } else if (lowered.find(query) != std::string::npos) {
        score = 3;
      } else if (is_subsequence(name, query)) {
        score = 4;
      }
    }
    if (score >= 0) {
      scored.push_back(Scored{path, score, depth_of(path)});
    }
  }
  std::stable_sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) {
    if (a.score != b.score) {
      return a.score < b.score;
    }
    if (a.depth != b.depth) {
      return a.depth < b.depth;
    }
    return a.path < b.path;
  });

  std::vector<CompletionItem> out;
  for (auto& entry : scored) {
    if (out.size() >= 50) {
      break;
    }
    const bool directory = !entry.path.empty() && entry.path.back() == '/';
    out.push_back(CompletionItem{"@" + entry.path, entry.path, "", directory});
  }
  return out;
}

} // namespace

std::vector<CompletionItem> builtin_commands() {
  return {
      {"/model", "/model", "<provider/model> — Select model", false},
      {"/thinking", "/thinking", "<off|low|medium|high|max> — Set thinking level", false},
      {"/compact", "/compact", "[instructions] — Compact the session context", false},
      {"/session", "/session", "Show session info and stats", false},
      {"/tree", "/tree", "Show session tree", false},
      {"/sessions", "/sessions", "List sessions for the current directory", false},
      {"/export", "/export", "[path] — Export session HTML or .jsonl", false},
      {"/resume", "/resume", "Resume another session (picker)", false},
      {"/import", "/import", "<file.jsonl> — Import a session and switch", false},
      {"/copy", "/copy", "Copy last assistant message", false},
      {"/login", "/login", "[provider] — Save an API key for a provider", false},
      {"/logout", "/logout", "[provider] — Remove provider credentials", false},
      {"/bug", "/bug", "[description] — Write a local bug report", false},
      {"/share", "/share", "Export HTML and create a GitHub gist (requires gh)", false},
      {"/changelog", "/changelog", "Show recent pith changes", false},
      {"/new", "/new", "Start a new session", false},
      {"/fork", "/fork", "Fork the current session", false},
      {"/name", "/name", "[name] — Show or set the session name", false},
      {"/tools", "/tools", "List enabled tools", false},
      {"/image", "/image", "<path> — Attach an image", false},
      {"/settings", "/settings", "Open settings menu", false},
      {"/plugins", "/plugins", "Show plugins, signatures and recent hooks", false},
      {"/scoped-models", "/scoped-models", "Enable/disable models for Ctrl+P cycling", false},
      {"/reload", "/reload", "Reload keybindings, theme, models and resources", false},
      {"/trust", "/trust", "Trust project-local .pith/AGENTS resources", false},
      {"/hotkeys", "/hotkeys", "Show keyboard shortcuts", false},
      {"/quit", "/quit", "Quit pith", false},
      {"/exit", "/exit", "Quit pith", false},
  };
}

std::vector<std::string> build_file_index(const std::filesystem::path& cwd,
                                          std::size_t max_entries) {
  std::vector<std::string> out;
  std::error_code ec;
  if (!std::filesystem::is_directory(cwd, ec)) {
    return out;
  }
  std::filesystem::recursive_directory_iterator it(
      cwd, std::filesystem::directory_options::skip_permission_denied, ec);
  const std::filesystem::recursive_directory_iterator end;
  while (it != end && out.size() < max_entries) {
    if (ec) {
      ec.clear();
      it.increment(ec);
      continue;
    }
    const auto& entry = *it;
    const std::string name = pi::fs::to_utf8(entry.path().filename());
    if (skip_component(name)) {
      if (entry.is_directory(ec)) {
        it.disable_recursion_pending();
      }
      it.increment(ec);
      continue;
    }
    std::error_code type_ec;
    const bool is_dir = entry.is_directory(type_ec);
    if (!type_ec && (is_dir || entry.is_regular_file(type_ec))) {
      std::error_code rel_ec;
      std::filesystem::path relative = std::filesystem::relative(entry.path(), cwd, rel_ec);
      if (!rel_ec) {
        std::string path = pi::fs::to_generic_utf8(relative);
        if (!path.empty()) {
          if (is_dir) {
            path.push_back('/');
          }
          out.push_back(std::move(path));
        }
      }
    }
    it.increment(ec);
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::optional<CompletionState> detect_completion(std::string_view text, std::size_t cursor,
                                                 const context::Resources& resources,
                                                 const std::vector<std::string>& file_index,
                                                 const std::vector<CompletionItem>& extra_commands) {
  if (cursor == 0 || cursor > text.size()) {
    return std::nullopt;
  }
  std::size_t start = cursor;
  while (start > 0 && !is_space(text[start - 1])) {
    --start;
  }
  const std::string_view token = text.substr(start, cursor - start);
  if (token.empty()) {
    return std::nullopt;
  }

  CompletionState state;
  state.token_start = start;

  if (token.front() == '/') {
    state.is_file = false;
    state.query = std::string{token.substr(1)};
    std::vector<CompletionItem> all = builtin_commands();
    all.insert(all.end(), extra_commands.begin(), extra_commands.end());
    for (const auto& tmpl : resources.templates) {
      CompletionItem item;
      item.value = "/" + tmpl.name;
      item.label = item.value;
      item.description = tmpl.argument_hint.empty() ? tmpl.description
                                                    : tmpl.argument_hint + " — " + tmpl.description;
      all.push_back(std::move(item));
    }
    for (const auto& skill : resources.skills) {
      CompletionItem item;
      item.value = "/skill:" + skill.name;
      item.label = item.value;
      item.description = "[skill] " + skill.description;
      all.push_back(std::move(item));
    }
    for (const auto& prompt : resources.mcp_prompts) {
      std::string hint;
      for (const auto& argument : prompt.arguments) {
        hint += argument.required ? " <" + argument.name + ">" : " [" + argument.name + "]";
      }
      CompletionItem item;
      item.value = "/" + prompt.command;
      item.label = item.value;
      item.description = hint + " — " + prompt.description + " [mcp:" + prompt.server + "]";
      all.push_back(std::move(item));
    }
    state.items = filter_commands(all, state.query);
    if (state.items.empty()) {
      return std::nullopt;
    }
    return state;
  }

  if (token.front() == '@') {
    state.is_file = true;
    state.query = std::string{token.substr(1)};
    state.items = filter_files(file_index, state.query);
    if (state.items.empty()) {
      return std::nullopt;
    }
    return state;
  }

  return std::nullopt;
}

std::string apply_completion(const std::string& text, std::size_t cursor,
                             const CompletionState& state, const CompletionItem& item,
                             std::size_t& new_cursor) {
  const std::size_t start = std::min(state.token_start, text.size());
  const std::size_t end = std::min(cursor, text.size());
  std::string value = item.value;
  if (item.is_directory) {
    if (value.empty() || value.back() != '/') {
      value.push_back('/');
    }
  } else if (value.empty() || value.back() != ' ') {
    value.push_back(' ');
  }
  std::string out = text.substr(0, start) + value + text.substr(end);
  new_cursor = start + value.size();
  return out;
}

} // namespace pi::tui
