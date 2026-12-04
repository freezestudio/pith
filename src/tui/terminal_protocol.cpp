#include "tui/terminal_protocol.hpp"

#include "base/base64.hpp"
#include "base/crypto.hpp"
#include "base/fs.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>

namespace pi::tui {

namespace {

constexpr std::string_view kEsc = "\x1b";
constexpr std::string_view kSt = "\x1b\\";

bool valid_status_state(std::string_view state) {
  return state == "idle" || state == "working" || state == "done" ||
         state == "blocked" || state == "error";
}

bool valid_app(std::string_view app) {
  if (app.empty() || app.size() > 32) {
    return false;
  }
  return std::all_of(app.begin(), app.end(), [](unsigned char c) {
    return std::isalnum(c) != 0 || c == '_' || c == '.' || c == '+' || c == '-';
  });
}

bool has_control(std::string_view text) {
  for (const unsigned char c : text) {
    if (c < 0x20 || c == 0x7f) {
      return true;
    }
  }
  return false;
}

// 按 UTF-8 边界截断，避免把多字节字符切一半。
std::string truncate_utf8(std::string_view text, std::size_t max_bytes) {
  if (text.size() <= max_bytes) {
    return std::string{text};
  }
  std::size_t end = max_bytes;
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
    --end;
  }
  return std::string{text.substr(0, end)};
}

std::string percent_encode_argv_element(std::string_view text) {
  return pi::base::base64_encode(text);
}

bool valid_token(std::string_view token) {
  if (token.size() < 22 || token.size() > 64) {
    return false;
  }
  return std::all_of(token.begin(), token.end(), [](unsigned char c) {
    return std::isalnum(c) != 0 || c == '_' || c == '-';
  });
}

bool valid_argv(const std::vector<std::string>& argv) {
  if (argv.empty() || argv.front().empty() || argv.front().front() == '-') {
    return false;
  }
  for (const auto& arg : argv) {
    if (has_control(arg)) {
      return false;
    }
  }
  return true;
}

} // namespace

std::string osc_status(const StatusReport& report) {
  if (!valid_status_state(report.state)) {
    return {};
  }
  const std::string app = valid_app(report.app) ? report.app : "pith";
  std::string body = "state=" + report.state + ":app=" + app;
  if (report.state == "blocked" && !report.kind.empty()) {
    body += ":kind=" + report.kind;
  }
  if (!report.message.empty()) {
    body += ":msg=" + pi::base::base64_encode(truncate_utf8(report.message, 1536));
  }
  return std::string{kEsc} + "]7501;" + body + std::string{kSt};
}

std::string osc_status_clear() {
  return std::string{kEsc} + "]7501;state=clear" + std::string{kSt};
}

std::string osc_resume(const std::string& token, int pid, std::int64_t unix_time,
                       const std::vector<std::string>& argv, const std::string& cwd) {
  if (!valid_token(token) || pid <= 0 || unix_time <= 0 || !valid_argv(argv)) {
    return {};
  }
  std::string body = "pid=" + std::to_string(pid) + ":time=" + std::to_string(unix_time) +
                     ":argv=";
  for (std::size_t i = 0; i < argv.size(); ++i) {
    if (i > 0) {
      body.push_back(',');
    }
    body += percent_encode_argv_element(argv[i]);
  }
  if (!cwd.empty()) {
    if (!std::filesystem::path{pi::fs::from_utf8(cwd)}.is_absolute()) {
      return {};
    }
    body += ":cwd=" + pi::base::base64_encode(cwd);
  }
  const std::string mac = pi::crypto::sha256_hex(body + ":" + token);
  return std::string{kEsc} + "]7577;" + body + ":mac=" + mac + std::string{kSt};
}

std::string osc_resume_clear(const std::string& token, int pid, std::int64_t unix_time) {
  if (!valid_token(token) || pid <= 0 || unix_time <= 0) {
    return {};
  }
  const std::string body =
      "pid=" + std::to_string(pid) + ":time=" + std::to_string(unix_time) + ":clear=1";
  const std::string mac = pi::crypto::sha256_hex(body + ":" + token);
  return std::string{kEsc} + "]7577;" + body + ":mac=" + mac + std::string{kSt};
}

bool program_status_enabled() {
  for (const char* name : {"PITH_PROGRAM_STATUS", "PI_PROGRAM_STATUS"}) {
    const char* value = std::getenv(name);
    if (value == nullptr) {
      continue;
    }
    const std::string text{value};
    if (text == "0" || text == "false" || text == "no" || text == "off") {
      return false;
    }
    if (text == "1" || text == "true" || text == "yes" || text == "on") {
      return true;
    }
  }
  return false;
}

std::optional<std::string> resume_token() {
  const char* value = std::getenv("OSC7577_TOKEN");
  if (value == nullptr) {
    return std::nullopt;
  }
  const std::string token{value};
  if (!valid_token(token)) {
    return std::nullopt;
  }
  return token;
}

} // namespace pi::tui
