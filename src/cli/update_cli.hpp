#pragma once

// `pith update`：检查发布源的最新版本。只读检查，不自动替换二进制。
//
// 发布源 URL 由 --url 或 PITH_UPDATE_URL 提供，支持 Gitea/GitHub release
// JSON（tag_name/assets）与自定义字段：
//   {"version":"0.1.16","url":"…","sha256":"…","notes":"…"}

#include "provider/types.hpp"

#include <optional>
#include <string>

namespace pi::cli {

struct UpdateInfo {
  std::string version;
  std::string url;
  std::string sha256;
  std::string notes;
};

// 当前平台的发布标签，例如 linux-x86_64 / darwin-arm64 / windows-x86_64。
[[nodiscard]] std::string current_platform_tag();

// 比较点分版本（允许 v 前缀与预发布后缀）；candidate 比 current 新时返回 true。
[[nodiscard]] bool version_newer(const std::string& candidate, const std::string& current);

// 解析发布 JSON；找不到版本时返回 nullopt。asset 按平台标签匹配。
[[nodiscard]] std::optional<UpdateInfo>
parse_release_json(const provider::Json& root, const std::string& platform);

// `pith update` 子命令入口。
int run_update_command(int argc, char** argv);

} // namespace pi::cli
