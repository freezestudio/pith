#pragma once

// fullscreen transcript 的纯逻辑：按行追加、裁剪、prompt 行偏移与滚动钳制。
//
// 不依赖 App/终端，便于单测；渲染仍由 frontend/tui 负责。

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

} // namespace pi::tui
