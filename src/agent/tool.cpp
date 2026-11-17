#include "agent/tool.hpp"

#include <stdexcept>
#include <utility>

namespace pi::agent {

namespace {

provider::ToolSpec make_spec(const Tool& tool) {
  provider::ToolSpec spec;
  spec.name = std::string{tool.name()};
  spec.description = std::string{tool.description()};
  spec.parameters = tool.parameters();
  return spec;
}

bool deferred_exposure(ToolExposure exposure) noexcept {
  return exposure == ToolExposure::Deferred || exposure == ToolExposure::Codemode;
}

} // namespace

void ToolRegistry::add(std::shared_ptr<Tool> tool) {
  if (!tool) {
    throw std::invalid_argument("ToolRegistry::add 收到空指针");
  }
  const std::string name{tool->name()};
  if (name.empty()) {
    throw std::invalid_argument("工具名不能为空");
  }
  std::lock_guard lock(active_mutex_);
  if (index_.contains(name)) {
    throw std::invalid_argument("工具名重复: " + name);
  }
  index_.emplace(name, tools_.size());
  tools_.push_back(std::move(tool));
  if (auto_active(tools_.back()->exposure())) {
    active_.insert(name);
  }
}

void ToolRegistry::retain(const std::function<bool(const Tool&)>& keep) {
  std::lock_guard lock(active_mutex_);
  std::vector<std::shared_ptr<Tool>> kept;
  kept.reserve(tools_.size());
  std::unordered_set<std::string> next_active;
  for (auto& tool : tools_) {
    if (!keep(*tool)) {
      continue;
    }
    const std::string name{tool->name()};
    // 保留显式激活过的 Deferred 工具；Direct 工具按定义始终活跃。
    if (active_.contains(name) || auto_active(tool->exposure())) {
      next_active.insert(name);
    }
    kept.push_back(std::move(tool));
  }
  tools_ = std::move(kept);
  active_ = std::move(next_active);
  index_.clear();
  for (std::size_t i = 0; i < tools_.size(); ++i) {
    index_.emplace(std::string{tools_[i]->name()}, i);
  }
}

Tool* ToolRegistry::find(std::string_view name) {
  const auto it = index_.find(std::string{name});
  if (it == index_.end()) {
    return nullptr;
  }
  return tools_[it->second].get();
}

std::vector<provider::ToolSpec> ToolRegistry::specs() const {
  std::unordered_set<std::string> active;
  {
    std::lock_guard lock(active_mutex_);
    active = active_;
  }
  std::vector<provider::ToolSpec> out;
  out.reserve(active.size());
  for (const auto& tool : tools_) {
    if (!active.contains(std::string{tool->name()}) || !tool->available()) {
      continue;
    }
    out.push_back(make_spec(*tool));
  }
  return out;
}

std::vector<provider::ToolSpec> ToolRegistry::all_specs() const {
  std::vector<provider::ToolSpec> out;
  out.reserve(tools_.size());
  for (const auto& tool : tools_) {
    out.push_back(make_spec(*tool));
  }
  return out;
}

std::vector<const Tool*> ToolRegistry::all_tools() const {
  std::vector<const Tool*> out;
  out.reserve(tools_.size());
  for (const auto& tool : tools_) {
    out.push_back(tool.get());
  }
  return out;
}

std::vector<Tool*> ToolRegistry::deferred_tools() const {
  std::unordered_set<std::string> active;
  {
    std::lock_guard lock(active_mutex_);
    active = active_;
  }
  std::vector<Tool*> out;
  for (const auto& tool : tools_) {
    if (active.contains(std::string{tool->name()}) || !deferred_exposure(tool->exposure()) ||
        !tool->available()) {
      continue;
    }
    out.push_back(tool.get());
  }
  return out;
}

bool ToolRegistry::has_deferred() const {
  std::unordered_set<std::string> active;
  {
    std::lock_guard lock(active_mutex_);
    active = active_;
  }
  for (const auto& tool : tools_) {
    if (!active.contains(std::string{tool->name()}) && deferred_exposure(tool->exposure()) &&
        tool->available()) {
      return true;
    }
  }
  return false;
}

bool ToolRegistry::is_active(std::string_view name) const {
  std::lock_guard lock(active_mutex_);
  return active_.contains(std::string{name});
}

bool ToolRegistry::activate(std::string_view name) {
  std::lock_guard lock(active_mutex_);
  const auto it = index_.find(std::string{name});
  if (it == index_.end()) {
    return false;
  }
  if (tools_[it->second]->exposure() == ToolExposure::Hidden) {
    return false;
  }
  active_.insert(std::string{name});
  return true;
}

} // namespace pi::agent
