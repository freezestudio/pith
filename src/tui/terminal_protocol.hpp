#pragma once

// 终端协议：Program Status (OSC 7501) 与 Program Resume (OSC 7577)。
//
// 只负责构造转义序列与校验环境变量；是否发送由 TUI 决定。
// OSC 7577 仅在终端设置 OSC7577_TOKEN 时启用，mac = sha256(body + ":" + token)。

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

struct StatusReport {
  // idle / working / done / blocked / error
  std::string state;
  // blocked 时的 permission / question / auth。
  std::string kind;
  // 人类可读的一行；空表示不发送 msg。
  std::string message;
  std::string app = "pith";
};

// OSC 7501 状态报告；state 为空或未知时返回空串。
[[nodiscard]] std::string osc_status(const StatusReport& report);

// OSC 7501 state=clear。
[[nodiscard]] std::string osc_status_clear();

// OSC 7577 恢复命令；token/argv/cwd 不合法时返回空串。
[[nodiscard]] std::string osc_resume(const std::string& token, int pid, std::int64_t unix_time,
                                     const std::vector<std::string>& argv,
                                     const std::string& cwd = {});

// OSC 7577 clear（用户主动退出时调用）。
[[nodiscard]] std::string osc_resume_clear(const std::string& token, int pid,
                                           std::int64_t unix_time);

// PITH_PROGRAM_STATUS：1 强制开启，0 关闭，未设置时默认关闭。
[[nodiscard]] bool program_status_enabled();

// OSC7577_TOKEN；缺失或不合法（22–64 个 [A-Za-z0-9_-]）返回 nullopt。
[[nodiscard]] std::optional<std::string> resume_token();

} // namespace pi::tui
