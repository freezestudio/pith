#include "config/paths.hpp"

#include "session/store.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace pi::config {

std::filesystem::path default_agent_dir() {
  if (const char* env = std::getenv("PITH_AGENT_DIR"); env != nullptr && *env != '\0') {
    return std::filesystem::path{env};
  }
  if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
    return std::filesystem::path{home} / ".pith";
  }
  return std::filesystem::path{".pith"};
}

std::filesystem::path pi_agent_dir() {
  if (const char* env = std::getenv("PI_CODING_AGENT_DIR"); env != nullptr && *env != '\0') {
    return std::filesystem::path{env};
  }
  if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
    return std::filesystem::path{home} / ".pi" / "agent";
  }
  return {};
}

namespace {

std::filesystem::path cwd_session_dir(const std::filesystem::path& session_dir,
                                      const std::filesystem::path& cwd) {
  return session_dir / encode_cwd(cwd);
}

} // namespace

std::filesystem::path default_session_dir() {
  if (const char* env = std::getenv("PITH_AGENT_DIR"); env != nullptr && *env != '\0') {
    return std::filesystem::path{env} / "sessions";
  }
  if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
    return std::filesystem::path{home} / ".pith" / "sessions";
  }
  return std::filesystem::path{".pith"} / "sessions";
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

std::filesystem::path new_session_path_for_id(const std::filesystem::path& session_dir,
                                              const std::filesystem::path& cwd,
                                              std::string_view id) {
  std::string stamp = session::utc_timestamp_now();
  for (char& ch : stamp) {
    if (ch == ':' || ch == '.') {
      ch = '-';
    }
  }
  return cwd_session_dir(session_dir, cwd) / (stamp + "_" + std::string{id} + ".jsonl");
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

std::optional<std::filesystem::path>
resolve_session_reference(const std::filesystem::path& session_dir,
                          const std::filesystem::path& cwd, std::string_view reference,
                          std::string& error) {
  if (reference.empty()) {
    error = "会话引用为空";
    return std::nullopt;
  }

  const std::filesystem::path raw{reference};
  const std::filesystem::path direct = raw.is_absolute() ? raw : cwd / raw;
  std::error_code ec;
  if (std::filesystem::is_regular_file(direct, ec)) {
    return direct;
  }

  std::vector<std::filesystem::path> matches;
  std::vector<std::filesystem::path> candidates;
  if (std::filesystem::is_directory(session_dir, ec)) {
    for (const auto& item : std::filesystem::recursive_directory_iterator(
             session_dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
      if (ec) {
        break;
      }
      if (!item.is_regular_file() || item.path().extension() != ".jsonl") {
        continue;
      }
      candidates.push_back(item.path());
      const std::string name = item.path().filename().native();
      if (name.find(reference) != std::string::npos) {
        matches.push_back(item.path());
      }
    }
  }

  // 文件名只包含文件名里的 id；再扫描 header id（--session 支持完整/部分 ID）。
  for (const auto& candidate : candidates) {
    if (std::find(matches.begin(), matches.end(), candidate) != matches.end()) {
      continue;
    }
    std::ifstream in(candidate, std::ios::binary);
    std::string header_line;
    if (!std::getline(in, header_line)) {
      continue;
    }
    try {
      const auto header = session::Json::parse(header_line);
      const std::string id = header.value("id", "");
      if (!id.empty() && id.find(reference) != std::string::npos) {
        matches.push_back(candidate);
      }
    } catch (const std::exception&) {
      continue;
    }
  }
  std::sort(matches.begin(), matches.end());
  if (matches.empty()) {
    error = "找不到会话: " + std::string{reference};
    return std::nullopt;
  }
  if (matches.size() > 1) {
    // 完整文件名优先。
    for (const auto& match : matches) {
      if (match.filename() == raw.filename()) {
        return match;
      }
    }
    error = "会话引用不唯一: " + std::string{reference};
    for (std::size_t i = 0; i < std::min<std::size_t>(matches.size(), 5); ++i) {
      error += "\n  " + matches[i].filename().native();
    }
    return std::nullopt;
  }
  return matches.front();
}

void fork_session(const std::filesystem::path& source, const std::filesystem::path& dest,
                  const std::filesystem::path& cwd) {
  std::ifstream in(source, std::ios::binary);
  if (!in) {
    throw std::runtime_error("无法打开会话文件: " + source.native());
  }

  std::string header_line;
  if (!std::getline(in, header_line) || header_line.empty()) {
    throw std::runtime_error("会话文件为空: " + source.native());
  }
  session::Json header = session::Json::parse(header_line);
  if (header.value("type", "") != "session") {
    throw std::runtime_error("不是 pi 会话文件: " + source.native());
  }
  header["id"] = session::generate_session_id();
  header["timestamp"] = session::utc_timestamp_now();
  header["cwd"] = cwd.native();

  std::error_code ec;
  if (dest.has_parent_path()) {
    std::filesystem::create_directories(dest.parent_path(), ec);
    if (ec) {
      throw std::runtime_error("无法创建会话目录: " + ec.message());
    }
  }
  std::ofstream out(dest, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("无法创建会话文件: " + dest.native());
  }
  out << header.dump() << '\n';

  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    out << line << '\n';
  }
  out.flush();
  if (!out) {
    throw std::runtime_error("写入会话文件失败: " + dest.native());
  }
}

} // namespace pi::config
