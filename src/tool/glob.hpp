#pragma once

// 轻量 glob：覆盖 fd / rg / minimatch 的常用子集。
// 支持 `*` `?` `**` `[abc]` `[a-z]` `[!a]` `{a,b}` 与 `\` 转义；
// 分隔符固定为 '/'。整串匹配，不做隐式前后缀。

#include <regex>
#include <string>
#include <string_view>

namespace pi::tool {

class Glob {
public:
  Glob() = default;
  explicit Glob(std::string_view pattern);

  [[nodiscard]] bool matches(std::string_view text) const;
  [[nodiscard]] bool empty() const noexcept { return source_.empty(); }
  [[nodiscard]] std::string_view source() const noexcept { return source_; }

private:
  std::string source_;
  std::regex regex_;
  bool valid_ = false;
};

// 一次性匹配（内部编译，适合少量调用/测试）。
[[nodiscard]] bool glob_match(std::string_view pattern, std::string_view text);

} // namespace pi::tool
