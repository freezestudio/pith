#include "cli/paths.hpp"

#include "session/store.hpp"

#include <algorithm>
#include <cstdlib>
#include <system_error>

namespace pi::cli {

namespace {

std::filesystem::path cwd_session_dir(const std::filesystem::path& session_dir,
                                      const std::filesystem::path& cwd) {
  return session_dir / encode_cwd(cwd);
}

} // namespace

std::filesystem::path default_session_dir() {
  if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
    return std::filesystem::path{home} / ".pi" / "agent" / "sessions";
  }
  return std::filesystem::path{".pi"} / "agent" / "sessions";
}

std::string encode_cwd(const std::filesystem::path& cwd) {
  std::string text = cwd.native();
  if (!text.empty() && text.front() == '/') {
    text.erase(text.begin());
  }
  for (char& ch : text) {
    if (ch == '/') {
      ch = '-';
    }
  }
  return "--" + text + "--";
}

std::filesystem::path new_session_path(const std::filesystem::path& session_dir,
                                       const std::filesystem::path& cwd) {
  std::string stamp = session::utc_timestamp_now();
  for (char& ch : stamp) {
    if (ch == ':' || ch == '.') {
      ch = '-';
    }
  }
  return cwd_session_dir(session_dir, cwd) /
         (stamp + "_" + session::generate_session_id() + ".jsonl");
}

std::vector<std::filesystem::path> list_sessions(const std::filesystem::path& session_dir,
                                                 const std::filesystem::path& cwd) {
  std::vector<std::filesystem::path> out;
  const auto dir = cwd_session_dir(session_dir, cwd);

  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec)) {
    return out;
  }

  for (const auto& item : std::filesystem::directory_iterator(dir, ec)) {
    if (!item.is_regular_file()) {
      continue;
    }
    if (item.path().extension() != ".jsonl") {
      continue;
    }
    out.push_back(item.path());
  }
  if (ec) {
    return {};
  }

  std::sort(out.begin(), out.end());
  return out;
}

std::optional<std::filesystem::path> latest_session(const std::filesystem::path& session_dir,
                                                    const std::filesystem::path& cwd) {
  const auto all = list_sessions(session_dir, cwd);
  if (all.empty()) {
    return std::nullopt;
  }
  return all.back();
}

} // namespace pi::cli
