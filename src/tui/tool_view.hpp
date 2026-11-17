#pragma once

// 工具块渲染：折叠/展开、diff 着色、命中检测。
//
// 颜色通过回调注入，避免依赖 App 的主题状态，便于单测。

#include "tui/view_state.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

enum class ToolLineStyle { Normal, Add, Del, Hunk, Error };

using ToolLinePainter =
    std::function<std::string(std::string_view text, ToolLineStyle style)>;

// 生成一个工具块在折叠/展开状态下的渲染行。
[[nodiscard]] std::vector<std::string>
render_tool_block(const LastToolOutput& block, bool expanded, const ToolLinePainter& paint);

// 命中测试：返回 line 所在的 block 索引；未命中返回 npos。
[[nodiscard]] std::size_t find_tool_block_at(const std::vector<LastToolOutput>& blocks,
                                             std::size_t line);

// 工具块状态：最近一次输出、fullscreen 历史块与全局展开状态。
class ToolView {
public:
  [[nodiscard]] LastToolOutput& last() noexcept { return last_; }
  [[nodiscard]] const LastToolOutput& last() const noexcept { return last_; }
  [[nodiscard]] std::vector<LastToolOutput>& blocks() noexcept { return blocks_; }
  [[nodiscard]] const std::vector<LastToolOutput>& blocks() const noexcept { return blocks_; }
  [[nodiscard]] bool& expanded() noexcept { return expanded_; }
  [[nodiscard]] bool expanded() const noexcept { return expanded_; }

  // 删除 transcript 头部 erased 行后，平移所有 block 的起始行。
  void trim_prefix(std::size_t erased);
  // 如果最后一个 block 对应 last()，同步引用。
  void sync_last();

private:
  LastToolOutput last_;
  std::vector<LastToolOutput> blocks_;
  bool expanded_ = false;
};

} // namespace pi::tui
