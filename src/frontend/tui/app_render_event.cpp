#include "frontend/tui/app.hpp"

#include "tui/app_helpers.hpp"
#include "tui/transcript_model.hpp"

#include "config/paths.hpp"
#include "auth/auth.hpp"
#include "context/compaction.hpp"
#include "context/settings.hpp"
#include "session/export_html.hpp"
#include "tui/clipboard.hpp"
#include "tui/component.hpp"
#include "tui/external_editor.hpp"
#include "tui/terminal_image.hpp"
#include "base/image.hpp"
#include "base/utf8.hpp"


#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pi::tui {

using namespace detail;

void App::render_event(const agent::AgentEvent& event) {
  // 事件在 agent worker 线程到达；transcript_/tool_view_ 同时会被主线程
  // 的点击、滚动与整帧渲染读取，统一由 io_ 串行化。
  std::lock_guard render_lock(io_);
  using Kind = agent::AgentEvent::Kind;

  switch (event.kind) {
    case Kind::AgentStart:
      report_status("working");
      update_resume_command();
      break;
    case Kind::CompactionStart:
      report_status("working");
      break;
    case Kind::CompactionEnd:
      if (!event.error.empty()) {
        report_status("error", {}, event.error.substr(0, event.error.find('\n')));
      } else {
        report_status("done");
      }
      break;
    case Kind::AgentEnd:
      if (event.reason == "aborted") {
        report_status("idle");
      } else if (event.reason == "error") {
        report_status("error", {}, event.error.substr(0, event.error.find('\n')));
      } else {
        report_status("done");
      }
      break;
    default:
      break;
  }

  switch (event.kind) {
  case Kind::MessageStart:
    flush_thinking(true);
    last_delta_channel_.clear();
    markdown_.reset();
    break;
  case Kind::AutoRetryStart:
    emit_line(paint("\u00b7 自动重试 " + std::to_string(event.retry_attempt) + "/" +
                        std::to_string(loop_.options().auto_retry_max) + "（" +
                        std::to_string(event.retry_delay_ms) + "ms）: " + one_line(event.error),
                    c_warning()));
    break;
  case Kind::AutoRetryEnd:
    break;
  case Kind::MessageDelta:
    if (event.phase != "delta") {
      break;
    }
    if (event.channel == "text") {
      flush_thinking(true);
      if (last_delta_channel_ == "thinking") {
        ensure_newline();
      }
      emit_text(markdown_.feed(event.text));
      last_delta_channel_ = "text";
    } else if (event.channel == "thinking") {
      if (hide_thinking_) {
        last_delta_channel_.clear();
      } else {
        if (last_delta_channel_ == "text") {
          ensure_newline();
        }
        thinking_pending_.append(event.text);
        flush_thinking(false);
        last_delta_channel_ = "thinking";
      }
    }
    break;
  case Kind::MessageEnd:
    flush_thinking(true);
    last_delta_channel_.clear();
    if (event.message.value("role", "") == "assistant") {
      ensure_newline();
      emit_text(markdown_.flush());
      markdown_.reset();
      ensure_blank_line();
      if (auto sample = cache_usage_sample(event.message)) {
        if (runtime_.settings.notices.cache_misses && last_cache_sample_) {
          if (auto notice = cache_miss_notice(*last_cache_sample_, *sample)) {
            emit_line(paint(*notice, c_dim()));
          }
        }
        last_cache_sample_ = std::move(sample);
      }
    }
    break;
  case Kind::ToolStart: {
    flush_thinking(true);
    tool_stream_id_ = event.tool_call_id;
    tool_stream_pending_.clear();
    tool_stream_lines_ = 0;
    tool_streamed_ = false;
    tool_stream_truncated_ = false;
    last_delta_channel_.clear();
    emit_text(markdown_.flush());
    markdown_.reset();
    ensure_newline();
    const std::string header = format_tool_header(event.tool_name, event.tool_arguments);
    emit_line(" " + clip(one_line(header), usable_width() > 2 ? usable_width() - 2 : 40));
    tool_stream_start_line_ = fullscreen_ ? transcript_.lines().size() : 0;
    break;
  }
  case Kind::ToolUpdate: {
    if (event.tool_call_id != tool_stream_id_ || tool_stream_truncated_) {
      break;
    }
    tool_streamed_ = true;
    tool_stream_pending_.append(event.text);
    std::string ready;
    while (true) {
      const std::size_t newline = tool_stream_pending_.find('\n');
      if (newline == std::string::npos) {
        break;
      }
      ready.append(tool_stream_pending_, 0, newline + 1);
      tool_stream_pending_.erase(0, newline + 1);
    }
    if (!ready.empty()) {
      tool_stream_lines_ += static_cast<std::size_t>(std::count(ready.begin(), ready.end(), '\n'));
      emit_indented(ready, c_dim());
    }
    if (tool_stream_lines_ > 200 || tool_stream_pending_.size() > 64 * 1024) {
      tool_stream_truncated_ = true;
      tool_stream_pending_.clear();
      ensure_newline();
      emit_line(paint(" \u2026 (stream truncated)", c_dim()));
    }
    break;
  }
  case Kind::ToolEnd: {
    ensure_newline();
    const bool is_error = event.tool_message.value("isError", false);
    const std::string full = message_text(event.tool_message);
    const std::string preview = format_output_preview(full);
    const char* color = is_error ? c_error() : c_dim();

    if (tool_streamed_ && event.tool_call_id == tool_stream_id_) {
      if (!tool_stream_pending_.empty()) {
        emit_indented(tool_stream_pending_ + "\n", is_error ? c_error() : c_dim());
        tool_stream_pending_.clear();
      }
      ensure_newline();
      if (is_error) {
        std::string_view tail{full};
        while (!tail.empty() && (tail.back() == '\n' || tail.back() == '\r')) {
          tail.remove_suffix(1);
        }
        const std::size_t line_start = tail.rfind('\n');
        const std::string_view status =
            line_start == std::string_view::npos ? tail : tail.substr(line_start + 1);
        if (!status.empty()) {
          emit_line(paint(" \u2717 " +
                              clip(one_line(status), usable_width() > 4 ? usable_width() - 4 : 20),
                          c_error()));
        }
      }
      tool_view_.last() = LastToolOutput{};
      tool_view_.last().valid = true;
      tool_view_.last().is_error = is_error;
      tool_view_.last().text = full;
      const auto details = event.tool_message.find("details");
      if (details != event.tool_message.end() && details->is_object()) {
        const auto wall = details->find("wallTimeSeconds");
        if (wall != details->end() && wall->is_number()) {
          emit_line(paint(" Took " + format_duration(wall->get<double>()), c_dim()));
        }
      }
      ensure_blank_line();
      if (fullscreen_) {
        auto raw = format_indented_lines(preview);
        std::vector<std::string> painted;
        painted.reserve(raw.size());
        for (const auto& line : raw) {
          painted.push_back(paint(line, color));
        }
        tool_view_.last().start_line = tool_stream_start_line_;
        const std::size_t end = transcript_.lines().size();
        tool_view_.last().collapsed_lines = painted;
        if (!tool_view_.expanded()) {
          // 流式结束后折叠为预览（与 pi 一致）；完整输出仍保留在 text 中。
          if (tool_view_.last().start_line <= end) {
            std::lock_guard lock(io_);
            transcript_.lines().erase(
                transcript_.lines().begin() +
                    static_cast<std::ptrdiff_t>(tool_view_.last().start_line),
                transcript_.lines().begin() + static_cast<std::ptrdiff_t>(end));
            transcript_.lines().insert(
                transcript_.lines().begin() +
                    static_cast<std::ptrdiff_t>(tool_view_.last().start_line),
                painted.begin(), painted.end());
          }
          tool_view_.last().line_count = painted.size();
          tool_view_.last().expanded = false;
        } else {
          tool_view_.last().line_count =
              end > tool_view_.last().start_line ? end - tool_view_.last().start_line : 0;
          tool_view_.last().expanded = true;
        }
        if (tool_view_.last().line_count > 0) {
          if (tool_view_.blocks().size() >= 200) {
            tool_view_.blocks().erase(tool_view_.blocks().begin());
          }
          tool_view_.blocks().push_back(tool_view_.last());
          if (tool_view_.expanded()) {
            apply_tool_expansion(true);
          } else {
            render_fullscreen();
          }
        }
      }
      tool_streamed_ = false;
      tool_stream_id_.clear();
      break;
    }

    std::string diff;
    if (event.tool_name == "edit") {
      const auto details = event.tool_message.find("details");
      if (details != event.tool_message.end() && details->is_object()) {
        if (const auto value = details->find("diff");
            value != details->end() && value->is_string()) {
          diff = value->get<std::string>();
        }
      }
    }

    if (!diff.empty()) {
      const std::size_t diff_limit = (!fullscreen_ && tool_view_.expanded()) ? 4000 : 12;
      const auto diff_lines = format_diff_preview(diff, diff_limit);
      tool_view_.last() = LastToolOutput{};
      tool_view_.last().valid = true;
      tool_view_.last().is_diff = true;
      tool_view_.last().text = diff;
      std::vector<std::string> painted;
      painted.reserve(diff_lines.size());
      for (const auto& line : diff_lines) {
        const char* patch_color = line.starts_with("+")    ? c_success()
                                  : line.starts_with("-")  ? c_error()
                                  : line.starts_with("@@") ? c_accent()
                                                           : c_dim();
        painted.push_back(paint(" " + line, patch_color));
      }
      if (fullscreen_) {
        {
          std::lock_guard lock(io_);
          const std::size_t start = transcript_.lines().size();
          tool_view_.last().collapsed_lines = painted;
          for (auto& line : painted) {
            transcript_.lines().push_back(std::move(line));
          }
          std::size_t erased = 0;
          if (transcript_.lines().size() > kMaxTranscriptLines) {
            erased = transcript_.lines().size() - kMaxTranscriptLines;
            transcript_.lines().erase(transcript_.lines().begin(),
                                    transcript_.lines().begin() +
                                        static_cast<std::ptrdiff_t>(erased));
          }
          tool_view_.last().start_line = start > erased ? start - erased : 0;
          tool_view_.last().line_count = tool_view_.last().collapsed_lines.size();
        }
        render_fullscreen();
      } else {
        for (const auto& line : painted) {
          emit_line(line);
        }
      }
      if (fullscreen_) {
        if (tool_view_.blocks().size() >= 200) {
          tool_view_.blocks().erase(tool_view_.blocks().begin());
        }
        tool_view_.blocks().push_back(tool_view_.last());
        if (tool_view_.expanded()) {
          apply_tool_expansion(true);
        }
      }
      ensure_blank_line();
      break;
    }

    tool_view_.last() = LastToolOutput{};
    tool_view_.last().valid = true;
    tool_view_.last().is_error = is_error;
    tool_view_.last().text = full;

    if (fullscreen_) {
      const auto raw = format_indented_lines(preview);
      std::vector<std::string> painted;
      painted.reserve(raw.size());
      for (const auto& line : raw) {
        painted.push_back(paint(line, color));
      }
      {
        std::lock_guard lock(io_);
        const std::size_t start = transcript_.lines().size();
        tool_view_.last().collapsed_lines = painted;
        for (auto& line : painted) {
          transcript_.lines().push_back(std::move(line));
        }
        std::size_t erased = 0;
        if (transcript_.lines().size() > kMaxTranscriptLines) {
          erased = transcript_.lines().size() - kMaxTranscriptLines;
          transcript_.lines().erase(transcript_.lines().begin(),
                                  transcript_.lines().begin() + static_cast<std::ptrdiff_t>(erased));
        }
        tool_view_.last().start_line = start > erased ? start - erased : 0;
        tool_view_.last().line_count = tool_view_.last().collapsed_lines.size();
      }
      render_fullscreen();
    } else {
      emit_indented(tool_view_.expanded() ? full : preview, color);
    }
    if (fullscreen_) {
      if (tool_view_.blocks().size() >= 200) {
        tool_view_.blocks().erase(tool_view_.blocks().begin());
      }
      tool_view_.blocks().push_back(tool_view_.last());
      if (tool_view_.expanded()) {
        apply_tool_expansion(true);
      }
    }
    ensure_newline();
    const auto details = event.tool_message.find("details");
    if (details != event.tool_message.end() && details->is_object()) {
      const auto wall = details->find("wallTimeSeconds");
      if (wall != details->end() && wall->is_number()) {
        emit_line(paint(" Took " + format_duration(wall->get<double>()), c_dim()));
      }
    }
    ensure_blank_line();
    break;
  }
  case Kind::CompactionStart: {
    ensure_newline();
    emit_line(paint("\u2026 Compacting context (" + event.reason + ")", c_dim()));
    break;
  }
  case Kind::CompactionEnd: {
    ensure_newline();
    if (event.aborted) {
      emit_line(paint("\u25a0 Compaction aborted", c_warning()));
    } else if (!event.error.empty()) {
      const bool nothing_to_do = event.error.find("无需操作") != std::string::npos;
      emit_line(paint(nothing_to_do ? "\u00b7 " + event.error
                                    : "\u2717 Compaction failed: " + event.error,
                      nothing_to_do ? c_dim() : c_error()));
    } else {
      emit_line(paint("\u2713 Context compacted: " + std::to_string(event.tokens_before) +
                          " \u2192 " + std::to_string(event.tokens_after),
                      c_success()));
      if (runtime_.settings.notices.compaction_costs) {
        const auto cost = event.usage.find("cost");
        const double total = cost != event.usage.end() && cost->is_object()
                                 ? cost->value("total", 0.0)
                                 : 0.0;
        if (total > 0.0) {
          char text[64];
          std::snprintf(text, sizeof(text), "\u00b7 compaction cost $%.4f", total);
          emit_line(paint(text, c_dim()));
        }
      }
    }
    break;
  }
  case Kind::AgentEnd: {
    flush_thinking(true);
    emit_text(markdown_.flush());
    markdown_.reset();
    ensure_newline();
    if (event.reason == "aborted") {
      emit_line(paint("\u25a0 Interrupted", c_warning()));
    } else if (event.reason != "completed") {
      emit_line(paint("\u2717 " + event.error, c_error()));
    }
    break;
  }
  default:
    break;
  }
}

} // namespace pi::tui
