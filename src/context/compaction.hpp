#pragma once

// 上下文压缩：阈值判断、切点选择、摘要请求与 compaction entry 落盘。
//
// 简化自 pi 的 compaction：
//   - 只做历史摘要，不做分支摘要；
//   - 切点落在 user message 上，避免拆开工具调用与工具结果；
//   - 摘要请求不带工具，使用独立的 system prompt。

#include "context/tokens.hpp"
#include "provider/provider.hpp"
#include "session/store.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace pi::context {

struct CompactionSettings {
  bool enabled = true;
  std::int64_t context_window = 1'000'000;
  std::int64_t reserve_tokens = 16'384;
  std::int64_t keep_recent_tokens = 20'000;
  // 摘要请求也按当前模型单价计费。
  provider::CostRates cost_rates;
};

struct CompactionResult {
  bool compacted = false;
  bool aborted = false;
  std::string error;
  std::string summary;
  std::string first_kept_entry_id;
  std::int64_t tokens_before = 0;
  std::int64_t estimated_tokens_after = 0;
  provider::Json usage = provider::Json::object();
};

struct BranchSummaryResult {
  bool summarized = false;
  bool aborted = false;
  std::string error;
  std::string summary;
  provider::Json usage = provider::Json::object();
};

[[nodiscard]] bool should_compact(const CompactionSettings& settings, std::int64_t context_tokens);

[[nodiscard]] CompactionResult
compact_session(session::Session& session, provider::Provider& provider,
                const CompactionSettings& settings, const std::string& custom_instructions,
                std::int64_t tokens_before, const std::atomic_bool* cancel = nullptr);

// 对一条被放弃的分支生成摘要；不写会话，由调用方 append_branch_summary。
[[nodiscard]] BranchSummaryResult
summarize_branch(provider::Provider& provider, const std::vector<const session::Entry*>& entries,
                 const std::atomic_bool* cancel = nullptr,
                 const provider::CostRates& cost_rates = {});

} // namespace pi::context
