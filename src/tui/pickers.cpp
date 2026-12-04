#include "tui/pickers.hpp"
#include "base/fs.hpp"

#include "tui/app_helpers.hpp"

#include "session/store.hpp"

#include <algorithm>

namespace pi::tui {

using namespace detail;

void move_selection(std::size_t& selected, std::size_t count, int delta) {
  if (count == 0) {
    return;
  }
  const auto size = static_cast<long long>(count);
  auto index = static_cast<long long>(selected) + delta;
  if (index < 0) {
    index = size - 1;
  } else if (index >= size) {
    index = 0;
  }
  selected = static_cast<std::size_t>(index);
}

void update_session_filter(SessionPicker& picker) {
  picker.items.clear();
  const std::string query = lower_copy(picker.query);
  for (const auto& item : picker.all_items) {
    if (query.empty()) {
      picker.items.push_back(item);
      continue;
    }
    const std::string name = lower_copy(item.name);
    const std::string path = lower_copy(pi::fs::to_utf8(item.path));
    if (name.find(query) != std::string::npos || path.find(query) != std::string::npos) {
      picker.items.push_back(item);
    }
  }
  if (picker.sort_by_name) {
    std::stable_sort(picker.items.begin(), picker.items.end(),
                     [](const SessionPickerItem& a, const SessionPickerItem& b) {
                       const std::string left =
                           lower_copy(a.name.empty() ? pi::fs::to_utf8(a.path.filename()) : a.name);
                       const std::string right =
                           lower_copy(b.name.empty() ? pi::fs::to_utf8(b.path.filename()) : b.name);
                       return left < right;
                     });
  }
  picker.selected = 0;
  picker.active = !picker.all_items.empty();
}

namespace {

bool tree_item_visible(const TreePicker& picker, const TreePickerItem& item) {
  return picker.filter == TreePicker::Filter::All ||
         (picker.filter == TreePicker::Filter::NoTools && !item.is_tool) ||
         (picker.filter == TreePicker::Filter::UserOnly && item.is_user) ||
         (picker.filter == TreePicker::Filter::LabeledOnly && picker.labels.contains(item.id));
}

} // namespace

void update_tree_filter(TreePicker& picker) {
  if (picker.query.empty()) {
    rebuild_tree_visible(picker);
    return;
  }
  picker.items.clear();
  const std::string query = lower_copy(picker.query);
  for (const auto& item : picker.all_items) {
    if (!tree_item_visible(picker, item)) {
      continue;
    }
    if (lower_copy(item.id).find(query) != std::string::npos ||
        lower_copy(item.preview).find(query) != std::string::npos) {
      picker.items.push_back(item);
    }
  }
  picker.selected = 0;
  picker.active = !picker.all_items.empty();
}

void rebuild_tree_visible(TreePicker& picker) {  std::string selected_id;
  if (picker.selected < picker.items.size()) {
    selected_id = picker.items[picker.selected].id;
  }
  picker.items.clear();
  std::vector<std::size_t> collapsed_depths;
  for (const auto& item : picker.all_items) {
    if (!tree_item_visible(picker, item)) {
      continue;
    }
    while (!collapsed_depths.empty() && item.depth <= collapsed_depths.back()) {
      collapsed_depths.pop_back();
    }
    if (!collapsed_depths.empty()) {
      continue;
    }
    picker.items.push_back(item);
    if (picker.collapsed.contains(item.id)) {
      collapsed_depths.push_back(item.depth);
    }
  }
  picker.selected = 0;
  if (!selected_id.empty()) {
    for (std::size_t i = 0; i < picker.items.size(); ++i) {
      if (picker.items[i].id == selected_id) {
        picker.selected = i;
        break;
      }
    }
  }
  picker.active = !picker.all_items.empty();
}

void PickerManager::close_others() {
  completion = CompletionState{};
  model.active = false;
  session.active = false;
  tree.active = false;
  settings.active = false;
  scoped_models.active = false;
  login.active = false;
}

void PickerManager::open_model(std::vector<const provider::ModelInfo*> all,
                               const provider::ModelInfo& current) {
  close_others();
  model = ModelPicker{};
  model.all_items = std::move(all);
  model.items = model.all_items;
  for (std::size_t i = 0; i < model.items.size(); ++i) {
    if (model.items[i]->provider == current.provider && model.items[i]->id == current.id) {
      model.selected = i;
      break;
    }
  }
  model.active = !model.items.empty();
}

void PickerManager::open_session(std::vector<SessionPickerItem> items,
                                 const std::filesystem::path& current) {
  close_others();
  session = SessionPicker{};
  session.all_items = std::move(items);
  session.items = session.all_items;
  for (std::size_t i = 0; i < session.items.size(); ++i) {
    if (session.items[i].path == current) {
      session.selected = i;
      break;
    }
  }
  session.active = !session.items.empty();
}

void PickerManager::open_tree(std::vector<TreePickerItem> items, const std::string& active_id) {
  close_others();
  tree.query.clear();
  tree.all_items = std::move(items);
  tree.items = tree.all_items;
  tree.selected = 0;
  if (!active_id.empty()) {
    for (std::size_t i = 0; i < tree.items.size(); ++i) {
      if (tree.items[i].id == active_id) {
        tree.selected = i;
        break;
      }
    }
  }
  tree.active = !tree.items.empty();
}

void PickerManager::open_settings(std::vector<SettingItem> items) {
  close_others();
  settings = SettingsPicker{};
  settings.items = std::move(items);
  settings.selected = 0;
  settings.active = true;
}

void PickerManager::open_scoped_models(std::vector<ScopedModelItem> items,
                                       const provider::ModelInfo& current) {
  close_others();
  scoped_models = ScopedModelsPicker{};
  scoped_models.items = std::move(items);
  for (std::size_t i = 0; i < scoped_models.items.size(); ++i) {
    const auto* info = scoped_models.items[i].info;
    if (info->provider == current.provider && info->id == current.id) {
      scoped_models.selected = i;
      break;
    }
  }
  scoped_models.active = !scoped_models.items.empty();
}

void PickerManager::open_login(std::vector<std::string> providers, const std::string& current) {
  close_others();
  login = LoginPicker{};
  login.providers = std::move(providers);
  for (std::size_t i = 0; i < login.providers.size(); ++i) {
    if (login.providers[i] == current) {
      login.selected = i;
      break;
    }
  }
  login.active = !login.providers.empty();
}

const provider::ModelInfo* PickerManager::selected_model() const {
  if (!model.active || model.selected >= model.items.size()) {
    return nullptr;
  }
  return model.items[model.selected];
}

const SessionPickerItem* PickerManager::selected_session() const {
  if (!session.active || session.selected >= session.items.size()) {
    return nullptr;
  }
  return &session.items[session.selected];
}

const TreePickerItem* PickerManager::selected_tree_item() const {
  if (!tree.active || tree.selected >= tree.items.size()) {
    return nullptr;
  }
  return &tree.items[tree.selected];
}

SettingItem* PickerManager::selected_setting() {
  if (settings.selected >= settings.items.size()) {
    return nullptr;
  }
  return &settings.items[settings.selected];
}

const ScopedModelItem* PickerManager::selected_scoped_model() const {
  if (scoped_models.selected >= scoped_models.items.size()) {
    return nullptr;
  }
  return &scoped_models.items[scoped_models.selected];
}

const std::string* PickerManager::selected_login_provider() const {
  if (login.selected >= login.providers.size()) {
    return nullptr;
  }
  return &login.providers[login.selected];
}

bool PickerManager::toggle_scoped_model() {
  if (scoped_models.items.empty() || scoped_models.selected >= scoped_models.items.size()) {
    return false;
  }
  auto& item = scoped_models.items[scoped_models.selected];
  item.enabled = !item.enabled;
  return true;
}

std::optional<std::pair<std::string, std::string>>
PickerManager::cycle_setting(bool forward) {
  SettingItem* item = selected_setting();
  if (item == nullptr || item->values.empty()) {
    return std::nullopt;
  }
  const std::size_t count = item->values.size();
  item->index = forward ? (item->index + 1) % count : (item->index + count - 1) % count;
  return std::pair<std::string, std::string>{item->key, item->values[item->index]};
}

Result<void> PickerManager::rename_selected_session(std::string_view name) {
  const SessionPickerItem* item = selected_session();
  if (item == nullptr) {
    return fail("没有选中的会话");
  }
  const std::filesystem::path path = item->path;
  try {
    auto target = session::Session::load(path);
    target.append_session_info(std::string{name});
  } catch (const std::exception& e) {
    return fail(std::string{"重命名失败: "} + e.what());
  }
  for (auto& session_item : session.all_items) {
    if (session_item.path == path) {
      session_item.name = std::string{name};
    }
  }
  return {};
}

Result<PickerManager::DeleteSessionResult>
PickerManager::delete_selected_session(const std::filesystem::path& current_path) {
  const SessionPickerItem* item = selected_session();
  if (item == nullptr) {
    return fail("没有选中的会话");
  }
  const std::filesystem::path path = item->path;
  if (path == current_path) {
    return fail("不能删除当前会话");
  }
  if (session.pending_delete != pi::fs::to_utf8(path)) {
    session.pending_delete = pi::fs::to_utf8(path);
    return DeleteSessionResult::NeedsConfirm;
  }
  std::error_code ec;
  if (!std::filesystem::remove(path, ec) || ec) {
    session.pending_delete.clear();
    return fail("删除失败: " + ec.message());
  }
  session.pending_delete.clear();
  session.all_items.erase(
      std::remove_if(session.all_items.begin(), session.all_items.end(),
                     [&](const SessionPickerItem& candidate) { return candidate.path == path; }),
      session.all_items.end());
  update_session_filter(session);
  if (session.selected >= session.items.size() && !session.items.empty()) {
    session.selected = session.items.size() - 1;
  }
  return DeleteSessionResult::Deleted;
}

} // namespace pi::tui
