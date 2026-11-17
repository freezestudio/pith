#pragma once

// RPC 模式入口：装配运行期并进入 JSONL stdio 循环。

#include "config/options.hpp"

namespace pi::rpc {

int run(const config::Options& options);

} // namespace pi::rpc
