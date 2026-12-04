#pragma once

// 上下文压缩：阈值判断、切点选择、摘要请求与 compaction entry 落盘。
//
// 简化自 pi 的 compaction：
//   - 只做历史摘要，不做分支摘要；
//   - 切点落在 user message 上，避免拆开工具调用与工具结果；
//   - 摘要请求不带工具，使用独立的 system prompt。

#include "context/tokens.hpp"
#include "provider/types.hpp"
#include "session/store.hpp"

#include <cstdint>
#include <functional>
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
  // 摘要请求的元数据与钩子；由 AgentLoop 填充，使其与正式请求走同一套
  // context / headers / before_provider_request 插件链。
  std::string provider;
  std::string model;
  std::string session_id;
  std::function<void(std::vector<std::string>&)> before_headers;
  std::function<void(std::vector<provider::Json>&)> context_hook;
  std::function<void(provider::ChatRequest&)> before_request;
};

struct CompactionResult {
  bool compacted = false;
  bool aborted = false;
  std::string error;
  std::string summary;
  std::string first_kept_entry_id;
  std::int64_t tokens_before = 0;
  // 被摘要区间内工具调用触及的文件（去重排序），同时写入 compaction details。
  std::vector<std::string> read_files;
  std::vector<std::string> modified_files;
  // 仅摘要 + 保留的历史消息；调用方加上 system/tools 才是完整上下文。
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
