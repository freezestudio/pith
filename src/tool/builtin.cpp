#include "tool/builtin.hpp"

#include "tool/bash.hpp"
#include "tool/edit.hpp"
#include "tool/read.hpp"
#include "tool/write.hpp"

#include <memory>

namespace pi::tool {

void register_builtin_tools(agent::ToolRegistry& registry) {
  registry.add(std::make_shared<ReadTool>());
  registry.add(std::make_shared<WriteTool>());
  registry.add(std::make_shared<EditTool>());
  registry.add(std::make_shared<BashTool>());
}

} // namespace pi::tool
