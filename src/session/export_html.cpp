#include "session/export_html.hpp"
#include "base/fs.hpp"

#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace pi::session {

namespace {

void escape_into(std::string& out, std::string_view text) {
  for (char c : text) {
    switch (c) {
    case '&':
      out += "&amp;";
      break;
    case '<':
      out += "&lt;";
      break;
    case '>':
      out += "&gt;";
      break;
    case '"':
      out += "&quot;";
      break;
    case '\'':
      out += "&#39;";
      break;
    default:
      out.push_back(c);
      break;
    }
  }
}

std::string escape(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  escape_into(out, text);
  return out;
}

void append_blocks(std::string& out, const MessageView& message) {
  for (const auto& block : message.blocks()) {
    const std::string type{block.type()};
    if (type == "text") {
      out += "<pre class=\"text\">";
      escape_into(out, block.text());
      out += "</pre>";
    } else if (type == "thinking") {
      out += "<details class=\"thinking\"><summary>thinking</summary><pre>";
      escape_into(out, block.thinking());
      out += "</pre></details>";
    } else if (type == "toolCall") {
      out += "<div class=\"tool-call\">tool call: <code>";
      escape_into(out, block.tool_name());
      out += "</code></div><pre class=\"args\">";
      if (const auto* args = block.arguments(); args != nullptr) {
        escape_into(out, args->dump(2));
      }
      out += "</pre>";
    } else if (type == "image") {
      out += "<div class=\"image\">[image: ";
      escape_into(out, block.mime_type());
      out += "]</div>";
    }
  }
}

void append_message(std::string& out, const Entry& entry) {
  const auto message = entry.message();
  const std::string role{message.role()};
  out += "<section class=\"entry message " + escape(role);
  if (role == "toolResult" && message.is_error()) {
    out += " error";
  }
  out += "\">\n<div class=\"role\">" + escape(role) + "</div>\n";
  if (role == "toolResult") {
    if (const auto name = message.tool_name()) {
      out += "<div class=\"meta\">tool: " + escape(*name) + "</div>";
    }
  } else if (role == "assistant") {
    if (const auto model = message.model()) {
      out += "<div class=\"meta\">" + escape(*model) + "</div>";
    }
  }
  append_blocks(out, message);
  out += "<div class=\"time\">" + escape(entry.timestamp()) + "</div>\n</section>\n";
}

void append_summary(std::string& out, const Entry& entry, std::string_view title) {
  out += "<details class=\"entry summary\"><summary>" + escape(title) + "</summary><pre>";
  escape_into(out, entry.raw().value("summary", ""));
  out += "</pre></details>\n";
}

} // namespace

std::filesystem::path export_html(const Session& session, const std::filesystem::path& output) {
  const std::filesystem::path target =
      output.empty() ? std::filesystem::path{session.path()}.replace_extension(".html") : output;
  std::error_code ec;
  if (target.has_parent_path()) {
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) {
      throw std::runtime_error("无法创建导出目录: " + ec.message());
    }
  }

  std::string html;
  html.reserve(64 * 1024);
  // 导出可能在 RPC 线程运行，agent 写线程仍在 append；用一致快照读取。
  const Session::Snapshot snapshot = session.snapshot();
  html += R"(<!doctype html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>pith session</title>
<style>
:root { color-scheme: dark; }
body { margin: 0; background: #101216; color: #d7dae0; font: 14px/1.55 -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif; }
header { padding: 18px 24px; border-bottom: 1px solid #2a2f3a; background: #151922; }
header h1 { margin: 0 0 6px; font-size: 16px; font-weight: 600; }
header .meta { color: #8b93a3; font-size: 12px; word-break: break-all; }
main { max-width: 980px; margin: 0 auto; padding: 18px 24px 48px; }
.entry { border-left: 2px solid #2a2f3a; margin: 14px 0; padding: 2px 0 2px 14px; }
.entry.user { border-color: #4f8cff; }
.entry.assistant { border-color: #32b57a; }
.entry.toolResult { border-color: #b08a2e; }
.entry.error { border-color: #d9534f; }
.entry .role { color: #8b93a3; font-size: 11px; text-transform: uppercase; letter-spacing: .08em; }
.entry .meta, .entry .time { color: #6f7787; font-size: 11px; }
.entry .time { margin-top: 4px; }
pre { margin: 6px 0; padding: 10px 12px; background: #171b23; border: 1px solid #242a35; border-radius: 6px; overflow: auto; white-space: pre-wrap; word-break: break-word; font: 12.5px/1.5 ui-monospace, SFMono-Regular, Menlo, monospace; }
.tool-call { color: #9db4d8; font-size: 12px; margin-top: 4px; }
.thinking summary, .summary summary { cursor: pointer; color: #8b93a3; font-size: 12px; }
.summary pre { border-color: #3a3152; background: #1b1727; }
.info { color: #8b93a3; font-size: 12px; margin: 8px 0; }
</style></head><body>
)";
  html += "<header><h1>pith session</h1><div class=\"meta\">id: " + escape(session.header().id) +
          " &nbsp;·&nbsp; cwd: " + escape(session.header().cwd) + " &nbsp;·&nbsp; " +
          escape(session.header().timestamp) + "<br>file: " + escape(pi::fs::to_utf8(session.path()));
  const std::string name = snapshot.session_name();
  if (!name.empty()) {
    html += " &nbsp;·&nbsp; name: " + escape(name);
  }
  html += "</div></header>\n<main>\n";

  for (const auto& entry : snapshot.entries) {
    if (entry.is_message()) {
      append_message(html, entry);
    } else if (entry.is("branch_summary")) {
      append_summary(html, entry, "branch summary");
    } else if (entry.is("compaction")) {
      append_summary(html, entry, "compaction summary");
    } else if (entry.is("session_info")) {
      const std::string info_name = entry.raw().value("name", "");
      html += "<div class=\"info\">session name: " + escape(info_name) + "</div>\n";
    } else if (entry.is("custom")) {
      html +=
          "<div class=\"info\">custom: " + escape(entry.raw().value("customType", "")) + "</div>\n";
    }
  }
  html += "</main></body></html>\n";

  std::ofstream out(target, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("无法写入导出文件: " + pi::fs::to_utf8(target));
  }
  out.write(html.data(), static_cast<std::streamsize>(html.size()));
  out.flush();
  if (!out) {
    throw std::runtime_error("写入导出文件失败: " + pi::fs::to_utf8(target));
  }
  return target;
}

} // namespace pi::session
