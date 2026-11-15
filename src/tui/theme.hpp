#pragma once

// TUI 主题：语义颜色角色 → ANSI 序列。
//
// 内置 dark/light，支持 JSON 主题文件；颜色名映射到 16 色，
// 也可直接写 ANSI 转义序列。

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace pi::tui {

enum class ColorRole {
  Text,
  Dim,
  Accent,
  Success,
  Warning,
  Error,
  Code,
  Border,
  User,
  Assistant,
  Tool,
  Status,
};

struct Theme {
  std::string name = "dark";
  std::string text;
  std::string dim = "\x1b[2m";
  std::string accent = "\x1b[36m";
  std::string success = "\x1b[32m";
  std::string warning = "\x1b[33m";
  std::string error = "\x1b[31m";
  std::string code = "\x1b[36m";
  std::string border = "\x1b[2m";
  std::string user = "\x1b[36m";
  std::string assistant;
  std::string tool = "\x1b[35m";
  std::string status = "\x1b[2m";
  bool bold_headings = true;

  [[nodiscard]] const std::string& color(ColorRole role) const;
};

[[nodiscard]] Theme builtin_theme(std::string_view name);

// 解析 JSON 主题；extends 支持 dark/light。
[[nodiscard]] std::optional<Theme> load_theme_file(const std::filesystem::path& path,
                                                   std::string& error);

// 按名称查找 agent/themes 或项目资源目录下的 themes。
[[nodiscard]] std::optional<Theme> find_theme(std::string_view name,
                                              const std::filesystem::path& agent_dir,
                                              const std::filesystem::path& project_dir,
                                              bool load_project, std::string& error);

// 颜色名 / ANSI 序列 → ANSI 序列（空字符串表示默认色）。
[[nodiscard]] std::string ansi_for_color(std::string_view value);

} // namespace pi::tui
