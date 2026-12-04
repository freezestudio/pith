#pragma once

// 发布产物的平台标签，与 scripts/release*.sh / release_windows.ps1 的命名一致。

#include <string>

namespace pi::platform {

// linux-x86_64 / linux-arm64 / darwin-x86_64 / darwin-arm64 / windows-x86_64 / windows-arm64
[[nodiscard]] std::string release_platform_tag();

} // namespace pi::platform
