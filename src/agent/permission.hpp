#pragma once

// 工具权限策略：按工具名（支持 glob）决定 allow / ask / deny。
//
// 策略只负责判定；ask 的交互确认由宿主（TUI/RPC）通过 AgentOptions::confirm_tool
// 提供。没有确认回调时 ask 按拒绝处理（print 等非交互模式）。

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::agent {

enum class PermissionMode { Allow, Ask, Deny };

struct PermissionRule {
  std::string pattern;
  PermissionMode mode = PermissionMode::Allow;
};

struct PermissionPolicy {
  PermissionMode default_mode = PermissionMode::Allow;
  // 后匹配的规则覆盖先匹配的规则。
  std::vector<PermissionRule> rules;

  [[nodiscard]] PermissionMode resolve(std::string_view tool,
                                       std::string* matched_pattern = nullptr) const;
};

[[nodiscard]] bool parse_permission_mode(std::string_view text, PermissionMode& out);
[[nodiscard]] const char* permission_mode_name(PermissionMode mode);

} // namespace pi::agent
