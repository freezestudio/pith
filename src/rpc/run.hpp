#pragma once

// RPC 模式入口：装配运行期并进入 JSONL stdio 循环。

#include "cli/args.hpp"

namespace pi::rpc {

int run(const cli::Options& options);

} // namespace pi::rpc
