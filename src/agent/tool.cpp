#include "agent/tool.hpp"

#include <stdexcept>
#include <utility>

namespace pi::agent {

void ToolRegistry::add(std::shared_ptr<Tool> tool) {
  if (!tool) {
    throw std::invalid_argument("ToolRegistry::add 收到空指针");
  }
  const std::string name{tool->name()};
  if (name.empty()) {
    throw std::invalid_argument("工具名不能为空");
  }
  if (index_.contains(name)) {
    throw std::invalid_argument("工具名重复: " + name);
  }
  index_.emplace(name, tools_.size());
  tools_.push_back(std::move(tool));
}

Tool* ToolRegistry::find(std::string_view name) {
  const auto it = index_.find(std::string{name});
  if (it == index_.end()) {
    return nullptr;
  }
  return tools_[it->second].get();
}

std::vector<provider::ToolSpec> ToolRegistry::specs() const {
  std::vector<provider::ToolSpec> out;
  out.reserve(tools_.size());
  for (const auto& tool : tools_) {
    provider::ToolSpec spec;
    spec.name = std::string{tool->name()};
    spec.description = std::string{tool->description()};
    spec.parameters = tool->parameters();
    out.push_back(std::move(spec));
  }
  return out;
}

} // namespace pi::agent
