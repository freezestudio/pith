#pragma once

#include "cli/args.hpp"

namespace pi::cli {

int run_cli(const Options& options);

// 原有骨架冒烟：SSE / UTF-8 / stdexec。
int run_selftest();

} // namespace pi::cli
