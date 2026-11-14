#pragma once

// 会话导出：生成自包含 HTML（无外部资源）。

#include "session/store.hpp"

#include <filesystem>

namespace pi::session {

// output 为空时写到 <session>.html。
[[nodiscard]] std::filesystem::path export_html(const Session& session,
                                                const std::filesystem::path& output = {});

} // namespace pi::session
