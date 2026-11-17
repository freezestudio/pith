#pragma once

// fullscreen transcript 的纯逻辑：按行追加、裁剪、prompt 行偏移与滚动钳制。
//
// 不依赖 App/终端，便于单测；渲染仍由 frontend/tui 负责。

#include "tui/view_state.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

struct TranscriptTrim {
  std::size_t erased = 0;
};

// 追加文本：按 '\n' 切成行；保留最后一行到 pending。
// 超出 max_lines 时从头部删除，并同步 prompt_lines / tool_stream_start_line。
TranscriptTrim append_transcript(std::vector<std::string>& lines, std::string& pending,
                                 std::string_view text, std::size_t max_lines,
                                 std::vector<std::size_t>& prompt_lines,
                                 std::size_t& tool_stream_start_line);

// 删除头部 erased 行后，把所有 prompt 行号向前平移（最小为 0）。
void adjust_prompt_lines(std::vector<std::size_t>& prompt_lines, std::size_t erased);

// 滚动偏移钳制到 [0, max]。
void clamp_scroll(std::size_t& offset, int delta, std::size_t max_offset);

// fullscreen transcript 状态。
class TranscriptModel {
public:
  [[nodiscard]] std::vector<std::string>& lines() noexcept { return lines_; }
  [[nodiscard]] const std::vector<std::string>& lines() const noexcept { return lines_; }
  [[nodiscard]] std::string& pending() noexcept { return pending_; }
  [[nodiscard]] const std::string& pending() const noexcept { return pending_; }
  [[nodiscard]] std::vector<FullscreenImage>& images() noexcept { return images_; }
  [[nodiscard]] const std::vector<FullscreenImage>& images() const noexcept { return images_; }
  [[nodiscard]] int& next_image_id() noexcept { return next_image_id_; }
  [[nodiscard]] std::size_t& scroll_offset() noexcept { return scroll_offset_; }
  [[nodiscard]] std::size_t scroll_offset() const noexcept { return scroll_offset_; }
  [[nodiscard]] std::vector<std::size_t>& prompt_lines() noexcept { return prompt_lines_; }
  [[nodiscard]] const std::vector<std::size_t>& prompt_lines() const noexcept {
    return prompt_lines_;
  }
  [[nodiscard]] std::size_t& viewport_start() noexcept { return viewport_start_; }
  [[nodiscard]] std::size_t viewport_start() const noexcept { return viewport_start_; }
  [[nodiscard]] std::size_t& viewport_height() noexcept { return viewport_height_; }
  [[nodiscard]] std::size_t viewport_height() const noexcept { return viewport_height_; }

  TranscriptTrim append(std::string_view text, std::size_t max_lines,
                        std::size_t& tool_stream_start_line);
  void scroll(int delta);
  void adjust_prompt_lines(std::size_t erased);
  void mark_prompt() { prompt_lines_.push_back(lines_.size()); }

  // 可见区域：行数（含未完成 pending 行）与按 viewport 高度计算的起始行。
  [[nodiscard]] std::size_t total_rows() const noexcept {
    return lines_.size() + (pending_.empty() ? 0 : 1);
  }
  [[nodiscard]] std::string_view row_at(std::size_t index) const noexcept;
  // 更新 viewport 高度、钳制 scroll 并计算 viewport_start。
  void set_viewport(std::size_t viewport);
  // 让目标行尽量出现在视口顶部（受最大滚动偏移限制）。
  void scroll_to_line(std::size_t line, std::size_t viewport);

private:
  std::vector<std::string> lines_;
  std::string pending_;
  std::vector<FullscreenImage> images_;
  int next_image_id_ = 1;
  std::size_t scroll_offset_ = 0;
  std::vector<std::size_t> prompt_lines_;
  std::size_t viewport_start_ = 0;
  std::size_t viewport_height_ = 0;
};

} // namespace pi::tui
