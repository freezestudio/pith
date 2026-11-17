#pragma once

// CLI 参数解析。纯字符串处理，不依赖第三方库。

#include "config/options.hpp"

#include <string>

namespace pi::cli {

using config::Options;

struct ParseResult {
  Options options;
  std::string error;
};

[[nodiscard]] ParseResult parse_args(int argc, char** argv);

[[nodiscard]] std::string help_text();

} // namespace pi::cli
