#pragma once

// TUI 选择器状态：补全、模型、会话、树、设置、模型循环、登录。
//
// 状态与 App 解耦；后续 PickerManager 可在此基础上接管过滤/动作逻辑。

#include "provider/models.hpp"
#include "tui/completion.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pi::tui {

struct ModelPicker {
  bool active = false;
  std::string query;
  std::vector<const provider::ModelInfo*> all_items;
  std::vector<const provider::ModelInfo*> items;
  std::size_t selected = 0;
};

struct SessionPickerItem {
  std::filesystem::path path;
  std::string name;
};

struct SessionPicker {
  bool active = false;
  std::string query;
  std::vector<SessionPickerItem> all_items;
  std::vector<SessionPickerItem> items;
  std::size_t selected = 0;
  bool show_path = false;
  bool sort_by_name = false;
  bool renaming = false;
  std::string rename_buffer;
  std::string pending_delete;
};

struct TreePickerItem {
  std::string id;
  std::size_t depth = 0;
  std::string preview;
  bool has_children = false;
  bool is_tool = false;
  bool is_user = false;
};

struct TreePicker {
  bool active = false;
  std::string query;
  std::vector<TreePickerItem> all_items;
  std::vector<TreePickerItem> items;
  std::size_t selected = 0;
  std::unordered_set<std::string> collapsed;
  std::unordered_map<std::string, std::string> labels;
  std::unordered_map<std::string, std::string> label_timestamps;
  bool show_label_time = false;
  bool labeling = false;
  std::string label_buffer;
  std::string label_target;
  enum class Filter { Default, NoTools, UserOnly, LabeledOnly, All };
  Filter filter = Filter::All;
};

struct SettingItem {
  std::string key;
  std::string label;
  std::vector<std::string> values;
  std::size_t index = 0;
};

struct SettingsPicker {
  bool active = false;
  std::vector<SettingItem> items;
  std::size_t selected = 0;
};

struct ScopedModelItem {
  const provider::ModelInfo* info = nullptr;
  bool enabled = false;
};

struct ScopedModelsPicker {
  bool active = false;
  std::vector<ScopedModelItem> items;
  std::size_t selected = 0;
};

struct LoginPicker {
  bool active = false;
  std::vector<std::string> providers;
  std::size_t selected = 0;
  bool entering_key = false;
  std::string provider;
  std::string key;
};

// 所有选择器/补全状态。动作方法仍在 frontend，后续可继续下沉。
class PickerManager {
public:
  ModelPicker model;
  SessionPicker session;
  TreePicker tree;
  SettingsPicker settings;
  ScopedModelsPicker scoped_models;
  LoginPicker login;
  CompletionState completion;

  void close_others();
  void open_model(std::vector<const provider::ModelInfo*> all, const provider::ModelInfo& current);
  void open_session(std::vector<SessionPickerItem> items, const std::filesystem::path& current);
  void open_tree(std::vector<TreePickerItem> items, const std::string& active_id);
  void open_settings(std::vector<SettingItem> items);
  void open_scoped_models(std::vector<ScopedModelItem> items,
                          const provider::ModelInfo& current);
  void open_login(std::vector<std::string> providers, const std::string& current);

  // 当前选中项；未激活/越界返回 nullptr。
  [[nodiscard]] const provider::ModelInfo* selected_model() const;
  [[nodiscard]] const SessionPickerItem* selected_session() const;
  [[nodiscard]] const TreePickerItem* selected_tree_item() const;
  [[nodiscard]] SettingItem* selected_setting();
  [[nodiscard]] const ScopedModelItem* selected_scoped_model() const;
  [[nodiscard]] const std::string* selected_login_provider() const;

  // 切换 scoped model 的启用状态；无选中项返回 false。
  bool toggle_scoped_model();
  // 切换 settings 当前项的取值；返回 (key, value)。
  [[nodiscard]] std::optional<std::pair<std::string, std::string>>
  cycle_setting(bool forward);

  // 会话重命名 / 删除（两次确认）。
  Result<void> rename_selected_session(std::string_view name);
  enum class DeleteSessionResult { NeedsConfirm, Deleted };
  Result<DeleteSessionResult> delete_selected_session(const std::filesystem::path& current_path);
};

// 选择器纯逻辑（可单测，不依赖 App/终端）。
void move_selection(std::size_t& selected, std::size_t count, int delta);
void update_session_filter(SessionPicker& picker);
void update_tree_filter(TreePicker& picker);
void rebuild_tree_visible(TreePicker& picker);

} // namespace pi::tui
