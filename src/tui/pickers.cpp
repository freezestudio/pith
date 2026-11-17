#include "tui/pickers.hpp"

#include "tui/app_helpers.hpp"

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
    const std::string path = lower_copy(item.path.native());
    if (name.find(query) != std::string::npos || path.find(query) != std::string::npos) {
      picker.items.push_back(item);
    }
  }
  if (picker.sort_by_name) {
    std::stable_sort(picker.items.begin(), picker.items.end(),
                     [](const SessionPickerItem& a, const SessionPickerItem& b) {
                       const std::string left =
                           lower_copy(a.name.empty() ? a.path.filename().native() : a.name);
                       const std::string right =
                           lower_copy(b.name.empty() ? b.path.filename().native() : b.name);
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

void rebuild_tree_visible(TreePicker& picker) {
  std::string selected_id;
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

} // namespace pi::tui
