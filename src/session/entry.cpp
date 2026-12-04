#include "session/entry.hpp"

#include "base/time.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <format>
#include <random>
#include <string>

namespace pi::session {

namespace {

// 读取对象中的字符串字段；缺失或类型不符返回空 view。
std::string_view str_field(const Json& obj, const char* key) noexcept {
  if (!obj.is_object()) {
    return {};
  }
  const auto it = obj.find(key);
  if (it == obj.end() || !it->is_string()) {
    return {};
  }
  return it->get_ref<const std::string&>();
}

std::optional<std::string_view> opt_str_field(const Json& obj, const char* key) noexcept {
  if (!obj.is_object()) {
    return std::nullopt;
  }
  const auto it = obj.find(key);
  if (it == obj.end() || !it->is_string()) {
    return std::nullopt;
  }
  return std::string_view{it->get_ref<const std::string&>()};
}

const Json* opt_object_field(const Json& obj, const char* key) noexcept {
  if (!obj.is_object()) {
    return nullptr;
  }
  const auto it = obj.find(key);
  if (it == obj.end() || !it->is_object()) {
    return nullptr;
  }
  return &*it;
}

} // namespace

std::string_view ContentBlock::type() const noexcept {
  return str_field(*raw_, "type");
}

std::string_view ContentBlock::text() const noexcept {
  return str_field(*raw_, "text");
}

std::string_view ContentBlock::thinking() const noexcept {
  return str_field(*raw_, "thinking");
}

std::string_view ContentBlock::thinking_signature() const noexcept {
  return str_field(*raw_, "thinkingSignature");
}

std::string_view ContentBlock::tool_call_id() const noexcept {
  return str_field(*raw_, "id");
}

std::string_view ContentBlock::tool_name() const noexcept {
  return str_field(*raw_, "name");
}

const Json* ContentBlock::arguments() const noexcept {
  return opt_object_field(*raw_, "arguments");
}

std::string_view ContentBlock::mime_type() const noexcept {
  return str_field(*raw_, "mimeType");
}

std::string_view ContentBlock::image_data() const noexcept {
  return str_field(*raw_, "data");
}

std::string_view MessageView::role() const noexcept {
  return raw_ == nullptr ? std::string_view{} : str_field(*raw_, "role");
}

std::vector<ContentBlock> MessageView::blocks() const {
  std::vector<ContentBlock> out;
  if (raw_ == nullptr || !raw_->is_object()) {
    return out;
  }
  const auto it = raw_->find("content");
  if (it == raw_->end() || !it->is_array()) {
    return out;
  }
  out.reserve(it->size());
  for (const auto& block : *it) {
    if (block.is_object()) {
      out.emplace_back(block);
    }
  }
  return out;
}

std::string MessageView::text() const {
  std::string out;
  for (const auto& block : blocks()) {
    if (block.type() == "text") {
      const auto part = block.text();
      out.append(part.data(), part.size());
    }
  }
  return out;
}

std::optional<std::string_view> MessageView::tool_call_id() const noexcept {
  return raw_ == nullptr ? std::nullopt : opt_str_field(*raw_, "toolCallId");
}

std::optional<std::string_view> MessageView::tool_name() const noexcept {
  return raw_ == nullptr ? std::nullopt : opt_str_field(*raw_, "toolName");
}

bool MessageView::is_error() const noexcept {
  if (raw_ == nullptr) {
    return false;
  }
  const auto it = raw_->find("isError");
  return it != raw_->end() && it->is_boolean() && it->get<bool>();
}

std::optional<std::string_view> MessageView::stop_reason() const noexcept {
  return raw_ == nullptr ? std::nullopt : opt_str_field(*raw_, "stopReason");
}

std::optional<std::string_view> MessageView::model() const noexcept {
  return raw_ == nullptr ? std::nullopt : opt_str_field(*raw_, "model");
}

std::optional<std::string_view> MessageView::provider() const noexcept {
  return raw_ == nullptr ? std::nullopt : opt_str_field(*raw_, "provider");
}

std::string_view Entry::type() const noexcept {
  return str_field(raw_, "type");
}

std::string_view Entry::id() const noexcept {
  return str_field(raw_, "id");
}

std::string_view Entry::timestamp() const noexcept {
  return str_field(raw_, "timestamp");
}

std::optional<std::string_view> Entry::parent_id() const noexcept {
  return opt_str_field(raw_, "parentId");
}

bool Entry::is(std::string_view type) const noexcept {
  return this->type() == type;
}

MessageView Entry::message() const noexcept {
  return MessageView{opt_object_field(raw_, "message")};
}

std::optional<std::string_view> Entry::first_kept_entry_id() const noexcept {
  return opt_str_field(raw_, "firstKeptEntryId");
}

std::string generate_entry_id() {
  // pi 会话格式要求 entry id 是 8 位小写 hex（32 bit），不能直接加宽，
  // 否则与 pi 的会话/分支工具不兼容。Session::append 在生成后会对内存索引
  // 循环重试，因此这里的 32 bit 空间只需要保证单次生成均匀，不需要全局
  // 唯一性；显式传入的重复 id 仍会报错。
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  static thread_local std::uniform_int_distribution<std::uint32_t> dist{0, 0xFFFFFFFFu};

  char buf[9];
  std::snprintf(buf, sizeof(buf), "%08x", dist(rng));
  return std::string{buf, 8};
}

std::string utc_timestamp_now() {
  const auto now = std::chrono::system_clock::now();
  const auto secs = std::chrono::time_point_cast<std::chrono::seconds>(now);
  const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(now - secs).count();

  const std::time_t tt = std::chrono::system_clock::to_time_t(secs);
  const std::tm tm = pi::base::gmtime_copy(tt);

  return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", tm.tm_year + 1900, tm.tm_mon + 1,
                     tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(millis));
}

std::int64_t epoch_millis_now() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

} // namespace pi::session
