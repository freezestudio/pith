#include "tui/cache_notice.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace pi::tui {

namespace {

constexpr std::int64_t kMinPromptTokens = 2'000;
constexpr double kPreviousHitFloor = 0.5;
constexpr double kCurrentHitCeiling = 0.2;
constexpr double kPromptScaleFloor = 0.7;

std::string percent(int value) {
  return std::to_string(value) + "%";
}

// 与 provider::format_token_count 同格式；tui 库不依赖 provider 实现。
std::string format_tokens(std::int64_t tokens) {
  char buffer[32];
  if (tokens >= 1'000'000) {
    std::snprintf(buffer, sizeof(buffer), "%.1fM", static_cast<double>(tokens) / 1'000'000.0);
  } else if (tokens >= 1'000) {
    std::snprintf(buffer, sizeof(buffer), "%.1fK", static_cast<double>(tokens) / 1'000.0);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(tokens));
    return buffer;
  }
  std::string text = buffer;
  const std::size_t dot = text.find('.');
  if (dot != std::string::npos && dot + 2 < text.size() && text[dot + 1] == '0') {
    text.erase(dot, 2);
  }
  return text;
}

} // namespace

double CacheUsageSample::hit_ratio() const {
  if (prompt_tokens <= 0) {
    return 0.0;
  }
  return static_cast<double>(cache_read_tokens) / static_cast<double>(prompt_tokens);
}

std::optional<CacheUsageSample> cache_usage_sample(const provider::Json& message) {
  if (!message.is_object() || message.value("role", "") != "assistant") {
    return std::nullopt;
  }
  const auto usage = message.find("usage");
  if (usage == message.end() || !usage->is_object()) {
    return std::nullopt;
  }
  const auto read_number = [&](const char* key) -> std::int64_t {
    const auto value = usage->find(key);
    return value != usage->end() && value->is_number() ? value->get<std::int64_t>() : 0;
  };
  CacheUsageSample sample;
  sample.provider = message.value("provider", "");
  sample.model = message.value("model", "");
  sample.cache_read_tokens = read_number("cacheRead");
  sample.prompt_tokens =
      read_number("input") + sample.cache_read_tokens + read_number("cacheWrite");
  if (sample.prompt_tokens <= 0) {
    return std::nullopt;
  }
  return sample;
}

std::optional<std::string> cache_miss_notice(const CacheUsageSample& previous,
                                             const CacheUsageSample& current) {
  if (previous.provider != current.provider || previous.model != current.model) {
    return std::nullopt;
  }
  if (previous.prompt_tokens < kMinPromptTokens ||
      current.prompt_tokens < kMinPromptTokens) {
    return std::nullopt;
  }
  if (static_cast<double>(current.prompt_tokens) <
      static_cast<double>(previous.prompt_tokens) * kPromptScaleFloor) {
    return std::nullopt;
  }
  const double previous_hit = previous.hit_ratio();
  const double current_hit = current.hit_ratio();
  if (previous_hit < kPreviousHitFloor || current_hit > kCurrentHitCeiling) {
    return std::nullopt;
  }
  if (current.cache_read_tokens >= previous.cache_read_tokens) {
    return std::nullopt;
  }
  const int before = static_cast<int>(previous_hit * 100.0);
  const int after = static_cast<int>(current_hit * 100.0);
  return "\u00b7 cache miss: " + format_tokens(current.prompt_tokens) +
         " prompt tokens re-billed (" + percent(before) + " \u2192 " + percent(after) +
         " cached)";
}

} // namespace pi::tui
