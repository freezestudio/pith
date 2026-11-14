#include "tool/builtin.hpp"

#include "tool/bash.hpp"
#include "tool/edit.hpp"
#include "tool/find.hpp"
#include "tool/grep.hpp"
#include "tool/ls.hpp"
#include "tool/read.hpp"
#include "tool/write.hpp"

#include <memory>

namespace pi::tool {

void register_builtin_tools(agent::ToolRegistry& registry) {
  registry.add(std::make_shared<ReadTool>());
  registry.add(std::make_shared<WriteTool>());
  registry.add(std::make_shared<EditTool>());
  registry.add(std::make_shared<BashTool>());
  registry.add(std::make_shared<GrepTool>());
  registry.add(std::make_shared<FindTool>());
  registry.add(std::make_shared<LsTool>());
}

} // namespace pi::tool
