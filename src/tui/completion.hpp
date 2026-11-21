#pragma once

// TUI 输入补全：`/` 命令（内置 + 模板 + skills）与 `@` 文件路径。
// 纯逻辑，便于单测；文件索引由调用方缓存。

#include "context/resources.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pi::tui {

struct CompletionItem {
  std::string value; // 插入文本，已含 `/` 或 `@` 前缀
  std::string label;
  std::string description;
  bool is_directory = false;
};

struct CompletionState {
  bool is_file = false;
  std::size_t token_start = 0;
  std::string query;
  std::vector<CompletionItem> items;
  std::size_t selected = 0;
};

[[nodiscard]] std::vector<CompletionItem> builtin_commands();

// 缓存文件索引：相对 cwd 的路径，目录带尾部 `/`。
[[nodiscard]] std::vector<std::string> build_file_index(const std::filesystem::path& cwd,
                                                        std::size_t max_entries = 20000);

// 根据光标前的 token 生成补全；无补全时返回 nullopt。
[[nodiscard]] std::optional<CompletionState>
detect_completion(std::string_view text, std::size_t cursor, const context::Resources& resources,
                  const std::vector<std::string>& file_index,
                  const std::vector<CompletionItem>& extra_commands = {});

// 用选中项替换 token；返回新文本并写回新光标。
[[nodiscard]] std::string apply_completion(const std::string& text, std::size_t cursor,
                                           const CompletionState& state, const CompletionItem& item,
                                           std::size_t& new_cursor);

} // namespace pi::tui
