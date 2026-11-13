#pragma once

// 会话 entry 的只读视图。
//
// pi 的会话文件是 JSONL（version 3）。每条 entry 都带 type/id/parentId/
// timestamp，id 与 parentId 构成树。这里不在解析时丢弃任何字段：原始
// ordered_json 完整保留，业务层通过轻量视图读取常用字段。这样新增的
// entry 类型与未识别字段都能无损 round-trip，不会因为本实现落后于
// 上游而破坏用户的会话文件。

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::session {

// 保留键顺序，保证读入再写出时与 pi 的输出逐字节一致。
using Json = nlohmann::ordered_json;

// pi 当前会话格式版本。
inline constexpr int kSessionVersion = 3;

// 一个 content 数组元素的视图（不拥有数据，生命周期跟随所属 entry）。
class ContentBlock {
public:
  explicit ContentBlock(const Json& raw) noexcept : raw_(&raw) {}

  [[nodiscard]] const Json& raw() const noexcept { return *raw_; }
  [[nodiscard]] std::string_view type() const noexcept;

  // text / thinking 块
  [[nodiscard]] std::string_view text() const noexcept;
  [[nodiscard]] std::string_view thinking() const noexcept;
  [[nodiscard]] std::string_view thinking_signature() const noexcept;

  // toolCall 块
  [[nodiscard]] std::string_view tool_call_id() const noexcept;
  [[nodiscard]] std::string_view tool_name() const noexcept;
  [[nodiscard]] const Json* arguments() const noexcept;

  // image 块（base64）
  [[nodiscard]] std::string_view mime_type() const noexcept;
  [[nodiscard]] std::string_view image_data() const noexcept;

private:
  const Json* raw_;
};

// message entry 的 message 字段视图。
class MessageView {
public:
  MessageView() = default;
  explicit MessageView(const Json* raw) noexcept : raw_(raw) {}

  [[nodiscard]] bool valid() const noexcept { return raw_ != nullptr; }
  explicit operator bool() const noexcept { return valid(); }

  [[nodiscard]] const Json& raw() const noexcept { return *raw_; }

  // user / assistant / system / toolResult
  [[nodiscard]] std::string_view role() const noexcept;

  [[nodiscard]] std::vector<ContentBlock> blocks() const;

  // 所有 text 块按顺序拼接（thinking 不参与）。
  [[nodiscard]] std::string text() const;

  // toolResult 专用字段
  [[nodiscard]] std::optional<std::string_view> tool_call_id() const noexcept;
  [[nodiscard]] std::optional<std::string_view> tool_name() const noexcept;
  [[nodiscard]] bool is_error() const noexcept;

  // assistant 专用字段
  [[nodiscard]] std::optional<std::string_view> stop_reason() const noexcept;
  [[nodiscard]] std::optional<std::string_view> model() const noexcept;
  [[nodiscard]] std::optional<std::string_view> provider() const noexcept;

private:
  const Json* raw_ = nullptr;
};

// 一条 JSONL entry。拥有原始 JSON 与原始行文本。
//
// 保留原始文本的原因：JS 的 JSON.stringify 与 nlohmann::json::dump 对
// 浮点数的文本表示不同（例如 0.000001536 vs 1.536e-06）。二者语义等价，
// 但要做到"加载 → 导出"逐字节不变，只能保存原行。
class Entry {
public:
  Entry() = default;
  Entry(Json raw, std::string raw_text) : raw_(std::move(raw)), text_(std::move(raw_text)) {}

  [[nodiscard]] const Json& raw() const noexcept { return raw_; }
  [[nodiscard]] std::string_view raw_text() const noexcept { return text_; }

  [[nodiscard]] std::string_view type() const noexcept;
  [[nodiscard]] std::string_view id() const noexcept;
  [[nodiscard]] std::string_view timestamp() const noexcept;

  // parentId 缺失或为 null 都表示树根。
  [[nodiscard]] std::optional<std::string_view> parent_id() const noexcept;

  [[nodiscard]] bool is(std::string_view type) const noexcept;
  [[nodiscard]] bool is_message() const noexcept { return is("message"); }

  // 仅当 type == "message" 时有效，否则返回空视图。
  [[nodiscard]] MessageView message() const noexcept;

  // compaction entry 的 firstKeptEntryId
  [[nodiscard]] std::optional<std::string_view> first_kept_entry_id() const noexcept;

private:
  Json raw_;
  std::string text_;
};

// 生成一个 entry id：8 位小写十六进制，与 pi 一致。
[[nodiscard]] std::string generate_entry_id();

// UTC ISO-8601，毫秒精度，形如 2026-11-13T08:00:00.123Z。
[[nodiscard]] std::string utc_timestamp_now();

// 当前 Unix 毫秒时间戳（message.timestamp 用这个）。
[[nodiscard]] std::int64_t epoch_millis_now();

} // namespace pi::session
