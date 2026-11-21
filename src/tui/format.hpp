#pragma once

// TUI 文本格式：原生 pi 风格的底部状态栏、工具标题与耗时。
// 纯函数，便于单测。

#include "provider/types.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

struct StatusInfo {
  std::int64_t input_tokens = 0;
  std::int64_t output_tokens = 0;
  std::int64_t cache_read_tokens = 0;
  std::int64_t cache_write_tokens = 0;
  // 最近一次请求的 cacheRead / (input + cacheRead + cacheWrite)；无数据时为 -1。
  double cache_hit_percent = -1.0;
  double cost = 0.0;
  std::int64_t context_tokens = 0;
  std::int64_t context_window = 0;
  bool auto_compaction = true;
  // 尚未消费的 steer/follow-up 条数。
  std::size_t queued_count = 0;
  std::string provider;
  std::string model;
  std::string thinking;
  // 空表示未启用；workspace 显示在工作区沙箱中。
  std::string sandbox;
  // 当前 git 分支；detached 时为短 hash，非仓库为空。
  std::string git_branch;
};

// 1000 进制，小写 k/M，去掉多余的 .0。
[[nodiscard]] std::string format_short_count(std::int64_t value);

// 单行状态栏，左侧指标右对齐到 width。上下文占用 ≥50% 用 warning_color，
// ≥75% 用 error_color（传入空串表示不着色）。
[[nodiscard]] std::string format_status_line(const StatusInfo& info, std::size_t width,
                                             std::string_view warning_color = {},
                                             std::string_view error_color = {});

// 读取 cwd 所在 git 仓库的当前分支；detached HEAD 返回短 hash，非仓库返回空。
[[nodiscard]] std::string detect_git_branch(const std::filesystem::path& cwd);

// 原生风格的工具标题：`$ cmd`、`read path`、`grep pattern` 等。
[[nodiscard]] std::string format_tool_header(std::string_view name, const provider::Json& args);

[[nodiscard]] std::string format_duration(double seconds);

// unified diff 预览：去掉 ---/+++ 头，最多 max_lines 行；超出追加一行省略提示。
[[nodiscard]] std::vector<std::string> format_diff_preview(std::string_view diff,
                                                           std::size_t max_lines = 12);

// 工具输出预览：最多 max_lines 行、每行 max_columns 个码点；超出加 `…`。
[[nodiscard]] std::string format_output_preview(std::string_view text, std::size_t max_lines = 6,
                                                std::size_t max_columns = 200);

// 把多行文本渲染为带一列缩进的 transcript 行（保留空行）。
[[nodiscard]] std::vector<std::string> format_indented_lines(std::string_view text);

} // namespace pi::tui
