#include "context/compaction.hpp"
#include "base/json.hpp"

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace pi::context {

namespace {

using Json = provider::Json;

constexpr std::string_view kSummarizationSystemPrompt =
    "You are a context summarization assistant. Your task is to read a conversation between a "
    "user and an AI assistant, then produce a structured summary following the exact format "
    "specified.\n\nDo NOT continue the conversation. Do NOT respond to any questions in the "
    "conversation. ONLY output the structured summary.";

constexpr std::string_view kSummarizationPrompt =
    R"PROMPT(The messages above are a conversation to summarize. Create a structured context checkpoint summary that another LLM will use to continue the work.

Use this EXACT format:

## Goal
[What is the user trying to accomplish? Can be multiple items if the session covers different tasks.]

## Constraints & Preferences
- [Any constraints, preferences, or requirements mentioned by user]
- [Or "(none)" if none were mentioned]

## Progress
### Done
- [x] [Completed tasks/changes]

### In Progress
- [ ] [Current work]

### Blocked
- [Issues preventing progress, if any]

## Key Decisions
- **[Decision]**: [Brief rationale]

## Next Steps
1. [Ordered list of what should happen next]

## Critical Context
- [Any data, examples, or references needed to continue]
- [Or "(none)" if not applicable]

Keep each section concise. Preserve exact file paths, function names, and error messages.)PROMPT";

std::string clip_for_summary(std::string_view text, std::size_t max_chars) {
  if (text.size() <= max_chars) {
    return std::string{text};
  }
  return std::string{text.substr(0, max_chars)} + "\n\n[... " +
         std::to_string(text.size() - max_chars) + " more characters truncated]";
}

std::string message_text(const Json& message) {
  const auto content = message.find("content");
  if (content == message.end()) {
    return {};
  }
  if (content->is_string()) {
    return content->get<std::string>();
  }
  if (!content->is_array()) {
    return {};
  }
  std::string out;
  for (const auto& block : *content) {
    if (!block.is_object()) {
      continue;
    }
    const std::string type = block.value("type", "");
    if (type == "text") {
      out += block.value("text", "");
    } else if (type == "toolCall") {
      out += "\n[tool call] " + block.value("name", "") + " ";
      const auto args = block.find("arguments");
      if (args != block.end()) {
        out += dump_json(*args);
      }
    }
  }
  return out;
}

std::string serialize_conversation(const std::vector<const session::Entry*>& entries,
                                   std::size_t end_index) {
  std::string out;
  for (std::size_t i = 0; i < end_index; ++i) {
    const session::Entry* entry = entries[i];
    if (!entry->is_message()) {
      if (entry->is("branch_summary")) {
        const std::string summary = entry->raw().value("summary", "");
        if (!summary.empty()) {
          if (!out.empty()) {
            out += "\n\n";
          }
          out += "Branch summary:\n";
          out += clip_for_summary(summary, 8000);
        }
      }
      continue;
    }
    const auto& message = entry->message().raw();
    const std::string role = message.value("role", "");
    if (role == "system") {
      continue;
    }
    if (!out.empty()) {
      out += "\n\n";
    }
    if (role == "toolResult") {
      out += "Tool result (" + message.value("toolName", std::string{"unknown"}) + "):\n";
      out += clip_for_summary(message_text(message), 2000);
    } else if (role == "assistant") {
      out += "Assistant:\n";
      out += clip_for_summary(message_text(message), 8000);
    } else {
      out += "User:\n";
      out += clip_for_summary(message_text(message), 8000);
    }
  }
  return out;
}

std::int64_t message_tokens(const session::Entry* entry) {
  if (!entry->is_message()) {
    return 0;
  }
  const std::string role = entry->message().raw().value("role", "");
  if (role == "system") {
    return 0;
  }
  return estimate_message_tokens(entry->message().raw());
}

struct TouchedFiles {
  std::vector<std::string> read;
  std::vector<std::string> modified;
};

// 从被摘要区间的工具调用中收集文件清单，供摘要 prompt 与 compaction details 使用。
void collect_touched_files(const std::vector<const session::Entry*>& entries, std::size_t end,
                           TouchedFiles& out) {
  std::set<std::string> read;
  std::set<std::string> modified;
  for (std::size_t i = 0; i < end; ++i) {
    const session::Entry* entry = entries[i];
    if (!entry->is_message()) {
      continue;
    }
    const Json& message = entry->message().raw();
    if (message.value("role", "") != "assistant") {
      continue;
    }
    const auto content = message.find("content");
    if (content == message.end() || !content->is_array()) {
      continue;
    }
    for (const auto& block : *content) {
      if (!block.is_object() || block.value("type", "") != "toolCall") {
        continue;
      }
      const std::string name = block.value("name", "");
      Json args = block.value("arguments", Json::object());
      if (args.is_string()) {
        args = Json::parse(args.get<std::string>(), nullptr, false);
      }
      const std::string path = args.is_object() ? args.value("path", "") : std::string{};
      if (path.empty()) {
        continue;
      }
      if (name == "write" || name == "edit") {
        modified.insert(path);
      } else if (name == "read") {
        read.insert(path);
      }
    }
  }
  out.read.assign(read.begin(), read.end());
  out.modified.assign(modified.begin(), modified.end());
}

std::string touched_files_section(const TouchedFiles& files) {
  if (files.read.empty() && files.modified.empty()) {
    return {};
  }
  std::string out = "\n\n# Files Touched\n";
  if (!files.modified.empty()) {
    out += "Modified:\n";
    for (const auto& path : files.modified) {
      out += "- " + path + "\n";
    }
  }
  if (!files.read.empty()) {
    out += "Read:\n";
    for (const auto& path : files.read) {
      out += "- " + path + "\n";
    }
  }
  return out;
}

} // namespace

bool should_compact(const CompactionSettings& settings, std::int64_t context_tokens) {
  if (!settings.enabled || settings.context_window <= 0) {
    return false;
  }
  return context_tokens > settings.context_window - settings.reserve_tokens;
}

CompactionResult compact_session(session::Session& session, provider::Provider& provider,
                                 const CompactionSettings& settings,
                                 const std::string& custom_instructions, std::int64_t tokens_before,
                                 const std::atomic_bool* cancel) {
  CompactionResult result;
  result.tokens_before = tokens_before;

  if (cancel != nullptr && cancel->load()) {
    result.aborted = true;
    return result;
  }
  if (!settings.enabled) {
    result.error = "自动压缩已关闭";
    return result;
  }

  const std::vector<const session::Entry*> entries = session.context_path();

  std::string previous_summary;
  if (!entries.empty() && entries.front()->is("compaction")) {
    previous_summary = entries.front()->raw().value("summary", "");
  }

  // 从末尾累计 token，优先切在 user 边界（普通多轮任务）。
  std::int64_t accumulated = 0;
  std::size_t cut = entries.size();
  bool split_turn = false;
  bool fallback_cut = false;
  for (std::size_t i = entries.size(); i > 0; --i) {
    const session::Entry* entry = entries[i - 1];
    if (!entry->is_message()) {
      continue;
    }
    const std::string role = entry->message().raw().value("role", "");
    if (role == "system") {
      continue;
    }
    accumulated += message_tokens(entry);
    if (accumulated >= settings.keep_recent_tokens && role == "user") {
      cut = i - 1;
      break;
    }
  }

  // 单轮长任务没有第二个 user 边界：允许切在 assistant，保留其后半段，
  // 把该轮前缀单独摘要（pi 的 split-turn 语义的 MVP）。
  if (cut == 0 || cut >= entries.size()) {
    accumulated = 0;
    cut = entries.size();
    for (std::size_t i = entries.size(); i > 0; --i) {
      const session::Entry* entry = entries[i - 1];
      if (!entry->is_message()) {
        continue;
      }
      const std::string role = entry->message().raw().value("role", "");
      if (role == "system") {
        continue;
      }
      accumulated += message_tokens(entry);
      if (accumulated >= settings.keep_recent_tokens && role == "assistant") {
        cut = i - 1;
        split_turn = true;
        fallback_cut = true;
        break;
      }
    }
  }

  // keepRecentTokens 比整轮还大时，至少保留最后一个 assistant 之后的内容。
  if (cut == 0 || cut >= entries.size()) {
    for (std::size_t i = 1; i < entries.size(); ++i) {
      if (entries[i]->is_message() &&
          entries[i]->message().raw().value("role", "") == "assistant") {
        cut = i;
        split_turn = true;
        fallback_cut = true;
        break;
      }
    }
  }

  if (cut == 0 || cut >= entries.size()) {
    result.error = "上下文不足以压缩（无需操作）";
    return result;
  }

  std::string conversation = serialize_conversation(entries, cut);
  // 切点紧跟在上一份 compaction 之后时，可摘要内容只有 previous_summary；
  // 仍应允许再压缩，而不是报“没有可摘要的消息”。
  if (conversation.empty() && previous_summary.empty()) {
    result.error = "没有可摘要的消息";
    return result;
  }

  std::int64_t kept_tokens = 0;
  for (std::size_t i = cut; i < entries.size(); ++i) {
    kept_tokens += message_tokens(entries[i]);
  }
  // 兜底切点可能保留几乎全部历史：摘要预算 + 保留量仍接近原上下文时，
  // 这次压缩不会带来收益，直接跳过，避免每轮反复发摘要请求。
  if (fallback_cut) {
    const std::int64_t summary_budget =
        std::min<std::int64_t>(4096, std::max<std::int64_t>(256, tokens_before / 4));
    if (kept_tokens + summary_budget >= tokens_before) {
      result.error = "压缩收益不足（保留内容已接近当前上下文）";
      return result;
    }
  }

  TouchedFiles touched;
  collect_touched_files(entries, cut, touched);
  result.read_files = touched.read;
  result.modified_files = touched.modified;

  std::string prompt = "# Conversation\n" + conversation + touched_files_section(touched) +
                       "\n\n# Instructions\n" + std::string{kSummarizationPrompt};
  if (!previous_summary.empty()) {
    prompt = "<previous-summary>\n" + previous_summary + "\n</previous-summary>\n\n" + prompt;
  }
  if (split_turn) {
    prompt += "\n\nThis checkpoint covers the earlier part of a turn that is only partially "
              "retained. Describe the user's request and progress so the retained later messages "
              "make sense.";
  }
  if (!custom_instructions.empty()) {
    prompt += "\n\nAdditional focus: " + custom_instructions;
  }

  provider::ChatRequest request;
  request.system = std::string{kSummarizationSystemPrompt};
  request.thinking = false;
  request.effort.clear();
  request.max_tokens = 4096;
  request.provider = settings.provider;
  request.model = settings.model;
  request.session_id = settings.session_id;

  Json user = Json::object();
  user["role"] = "user";
  user["content"] = Json::array({Json{{"type", "text"}, {"text", prompt}}});
  user["timestamp"] = session::epoch_millis_now();
  request.messages.push_back(std::move(user));
  if (settings.context_hook) {
    settings.context_hook(request.messages);
  }
  if (settings.before_headers) {
    settings.before_headers(request.extra_headers);
  }
  if (settings.before_request) {
    settings.before_request(request);
  }

  try {
    provider::ChatResult reply = provider.chat(request, {}, cancel);
    provider::apply_cost(reply.usage, settings.cost_rates);
    if (cancel != nullptr && cancel->load()) {
      result.aborted = true;
      return result;
    }
    if (reply.stop_reason == "error") {
      result.error = "摘要请求失败";
      return result;
    }
    if (reply.stop_reason == "length") {
      result.error = "摘要请求达到输出上限，结果不完整";
      return result;
    }
    if (reply.text.empty()) {
      result.error = "摘要为空";
      return result;
    }

    result.summary = reply.text;
    result.usage = provider::usage_to_json(reply.usage);

    const std::string first_kept = std::string{entries[cut]->id()};
    result.first_kept_entry_id = first_kept;
    Json details = Json::object();
    if (!result.read_files.empty()) {
      details["readFiles"] = result.read_files;
    }
    if (!result.modified_files.empty()) {
      details["modifiedFiles"] = result.modified_files;
    }
    session.append_compaction(result.summary, first_kept, tokens_before, result.usage,
                              std::nullopt, std::move(details));

    result.estimated_tokens_after = estimate_text_tokens(result.summary) + kept_tokens;
    result.compacted = true;
    return result;
  } catch (const std::exception& e) {
    if (cancel != nullptr && cancel->load()) {
      result.aborted = true;
      return result;
    }
    result.error = std::string{"摘要请求异常: "} + e.what();
    return result;
  }
}

BranchSummaryResult summarize_branch(provider::Provider& provider,
                                     const std::vector<const session::Entry*>& entries,
                                     const std::atomic_bool* cancel,
                                     const provider::CostRates& cost_rates) {
  BranchSummaryResult result;
  if (cancel != nullptr && cancel->load()) {
    result.aborted = true;
    return result;
  }

  std::string conversation = serialize_conversation(entries, entries.size());
  if (conversation.empty()) {
    result.error = "没有可摘要的消息";
    return result;
  }

  std::string prompt = "# Conversation\n" + conversation + "\n\n# Instructions\n" +
                       std::string{kSummarizationPrompt} +
                       "\n\nThis conversation is an abandoned branch. The user has switched to "
                       "another branch. Preserve goals, decisions, file paths, unresolved issues "
                       "and next steps that remain useful to continue the work.";

  provider::ChatRequest request;
  request.system = std::string{kSummarizationSystemPrompt};
  request.thinking = false;
  request.effort.clear();
  request.max_tokens = 4096;

  Json user = Json::object();
  user["role"] = "user";
  user["content"] = Json::array({Json{{"type", "text"}, {"text", prompt}}});
  user["timestamp"] = session::epoch_millis_now();
  request.messages.push_back(std::move(user));

  try {
    provider::ChatResult reply = provider.chat(request, {}, cancel);
    provider::apply_cost(reply.usage, cost_rates);
    if (cancel != nullptr && cancel->load()) {
      result.aborted = true;
      return result;
    }
    if (reply.stop_reason == "error") {
      result.error = "分支摘要请求失败";
      return result;
    }
    if (reply.stop_reason == "length") {
      result.error = "分支摘要达到输出上限，结果不完整";
      return result;
    }
    if (reply.text.empty()) {
      result.error = "分支摘要为空";
      return result;
    }
    result.summary = reply.text;
    result.usage = provider::usage_to_json(reply.usage);
    result.summarized = true;
    return result;
  } catch (const std::exception& e) {
    if (cancel != nullptr && cancel->load()) {
      result.aborted = true;
      return result;
    }
    result.error = std::string{"分支摘要异常: "} + e.what();
    return result;
  }
}

} // namespace pi::context
