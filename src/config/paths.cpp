#include "config/paths.hpp"

#include "base/fs.hpp"
#include "platform/fsutil.hpp"
#include "platform/process.hpp"
#include "session/store.hpp"

#include <algorithm>
#include <ranges>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace pi::config {

std::filesystem::path default_agent_dir() {
  if (const auto env = platform::get_env("PITH_AGENT_DIR"); env && !env->empty()) {
    return fs::from_utf8(*env);
  }
  if (const auto home = platform::home_dir(); !home.empty()) {
    return home / ".pith";
  }
  return std::filesystem::path{".pith"};
}

std::filesystem::path pi_agent_dir() {
  if (const auto env = platform::get_env("PI_CODING_AGENT_DIR"); env && !env->empty()) {
    return fs::from_utf8(*env);
  }
  if (const auto home = platform::home_dir(); !home.empty()) {
    return home / ".pi" / "agent";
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
  if (const auto env = platform::get_env("PITH_AGENT_DIR"); env && !env->empty()) {
    return fs::from_utf8(*env) / "sessions";
  }
  if (const auto home = platform::home_dir(); !home.empty()) {
    return home / ".pith" / "sessions";
  }
  return std::filesystem::path{".pith"} / "sessions";
}

std::string encode_cwd(const std::filesystem::path& cwd) {
  // 统一 generic（/）形式；Windows 盘符的 ':' 等由 sanitize_filename 处理。
  std::string text = fs::to_generic_utf8(cwd);
  if (!text.empty() && text.front() == '/') {
    text.erase(text.begin());
  }
  for (char& ch : text) {
    if (ch == '/') {
      ch = '-';
    }
  }
  return "--" + platform::sanitize_filename(text) + "--";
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

  std::ranges::sort(out);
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

Result<std::filesystem::path>
resolve_session_reference(const std::filesystem::path& session_dir,
                          const std::filesystem::path& cwd, std::string_view reference) {
  if (reference.empty()) {
    return fail("会话引用为空");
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
      const std::string name = pi::fs::to_utf8(item.path().filename());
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
  std::ranges::sort(matches);
  if (matches.empty()) {
    return fail("找不到会话: " + std::string{reference});
  }
  if (matches.size() > 1) {
    // 完整文件名优先。
    for (const auto& match : matches) {
      if (match.filename() == raw.filename()) {
        return match;
      }
    }
    std::string message = "会话引用不唯一: " + std::string{reference};
    for (std::size_t i = 0; i < std::min<std::size_t>(matches.size(), 5); ++i) {
      message += "\n  " + pi::fs::to_utf8(matches[i].filename());
    }
    return fail(std::move(message));
  }
  return matches.front();
}

void fork_session(const std::filesystem::path& source, const std::filesystem::path& dest,
                  const std::filesystem::path& cwd) {
  std::ifstream in(source, std::ios::binary);
  if (!in) {
    throw std::runtime_error("无法打开会话文件: " + pi::fs::to_utf8(source));
  }

  std::string header_line;
  if (!std::getline(in, header_line) || header_line.empty()) {
    throw std::runtime_error("会话文件为空: " + pi::fs::to_utf8(source));
  }
  session::Json header = session::Json::parse(header_line);
  if (header.value("type", "") != "session") {
    throw std::runtime_error("不是 pi 会话文件: " + pi::fs::to_utf8(source));
  }
  header["id"] = session::generate_session_id();
  header["timestamp"] = session::utc_timestamp_now();
  header["cwd"] = pi::fs::to_generic_utf8(cwd);

  std::error_code ec;
  if (dest.has_parent_path()) {
    std::filesystem::create_directories(dest.parent_path(), ec);
    if (ec) {
      throw std::runtime_error("无法创建会话目录: " + ec.message());
    }
  }
  std::ofstream out(dest, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("无法创建会话文件: " + pi::fs::to_utf8(dest));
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
    throw std::runtime_error("写入会话文件失败: " + pi::fs::to_utf8(dest));
  }
}

} // namespace pi::config
