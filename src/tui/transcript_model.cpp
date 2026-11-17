#include "tui/transcript_model.hpp"

#include <algorithm>
#include <utility>

namespace pi::tui {

TranscriptTrim append_transcript(std::vector<std::string>& lines, std::string& pending,
                                 std::string_view text, std::size_t max_lines,
                                 std::vector<std::size_t>& prompt_lines,
                                 std::size_t& tool_stream_start_line) {
  TranscriptTrim result;
  if (text.empty()) {
    return result;
  }
  pending.append(text);
  std::size_t start = 0;
  while (true) {
    const std::size_t newline = pending.find('\n', start);
    if (newline == std::string::npos) {
      break;
    }
    std::string line = pending.substr(start, newline - start);
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    lines.push_back(std::move(line));
    start = newline + 1;
  }
  if (start > 0) {
    pending.erase(0, start);
  }
  if (lines.size() > max_lines) {
    result.erased = lines.size() - max_lines;
    lines.erase(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(result.erased));
    adjust_prompt_lines(prompt_lines, result.erased);
    if (tool_stream_start_line >= result.erased) {
      tool_stream_start_line -= result.erased;
    } else {
      tool_stream_start_line = 0;
    }
  }
  return result;
}

void adjust_prompt_lines(std::vector<std::size_t>& prompt_lines, std::size_t erased) {
  if (erased == 0) {
    return;
  }
  for (auto& line : prompt_lines) {
    line = line >= erased ? line - erased : 0;
  }
}

void clamp_scroll(std::size_t& offset, int delta, std::size_t max_offset) {
  const auto next = static_cast<long long>(offset) + static_cast<long long>(delta);
  if (next < 0) {
    offset = 0;
  } else {
    offset = std::min(static_cast<std::size_t>(next), max_offset);
  }
}

TranscriptTrim TranscriptModel::append(std::string_view text, std::size_t max_lines,
                                       std::size_t& tool_stream_start_line) {
  return append_transcript(lines_, pending_, text, max_lines, prompt_lines_,
                           tool_stream_start_line);
}

void TranscriptModel::scroll(int delta) { clamp_scroll(scroll_offset_, delta, lines_.size()); }

void TranscriptModel::adjust_prompt_lines(std::size_t erased) {
  pi::tui::adjust_prompt_lines(prompt_lines_, erased);
}

std::string_view TranscriptModel::row_at(std::size_t index) const noexcept {
  if (index < lines_.size()) {
    return lines_[index];
  }
  if (index == lines_.size() && !pending_.empty()) {
    return pending_;
  }
  return {};
}

void TranscriptModel::set_viewport(std::size_t viewport) {
  const std::size_t total = total_rows();
  const std::size_t max_offset = total > viewport ? total - viewport : 0;
  scroll_offset_ = std::min(scroll_offset_, max_offset);
  viewport_height_ = viewport;
  viewport_start_ = total > viewport ? total - viewport - scroll_offset_ : 0;
}

void TranscriptModel::scroll_to_line(std::size_t line, std::size_t viewport) {
  const std::size_t total = total_rows();
  const std::size_t max_offset = total > viewport ? total - viewport : 0;
  const std::size_t clamped = std::min(line, max_offset);
  scroll_offset_ = total > viewport ? total - viewport - clamped : 0;
  viewport_height_ = viewport;
  viewport_start_ = clamped;
}

} // namespace pi::tui
