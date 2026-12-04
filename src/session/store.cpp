#include "session/store.hpp"
#include "base/fs.hpp"

#include "base/json.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace pi::session {

namespace {

std::string describe(const std::filesystem::path& path, std::size_t line, std::string_view msg) {
  std::string out = pi::fs::to_utf8(path);
  if (line != 0) {
    out += ':';
    out += std::to_string(line);
  }
  out += ": ";
  out.append(msg.data(), msg.size());
  return out;
}

std::string require_string(const Json& obj, const char* key, const std::filesystem::path& path,
                           std::size_t line) {
  const auto it = obj.find(key);
  if (it == obj.end() || !it->is_string() || it->get_ref<const std::string&>().empty()) {
    throw std::runtime_error(describe(path, line, std::string{"缺少字符串字段 "} + key));
  }
  return it->get<std::string>();
}

std::string unique_entry_id(std::unordered_set<std::string>& used) {
  for (int attempt = 0; attempt < 100; ++attempt) {
    std::string id = generate_entry_id();
    if (!used.contains(id)) {
      used.insert(id);
      return id;
    }
  }
  std::string id = generate_entry_id();
  used.insert(id);
  return id;
}

// v1 → v2：补 id/parentId 树结构，并把 firstKeptEntryIndex 换成 firstKeptEntryId。
void migrate_v1_to_v2(std::vector<std::pair<Json, std::string>>& entries) {
  std::unordered_set<std::string> used;
  std::string previous;
  for (auto& [entry, text] : entries) {
    (void)text;
    const std::string id = unique_entry_id(used);
    entry["id"] = id;
    entry["parentId"] = previous.empty() ? Json(nullptr) : Json(previous);
    previous = id;
  }
  // 第二遍：此时所有 id 都已确定。
  for (std::size_t i = 0; i < entries.size(); ++i) {
    Json& entry = entries[i].first;
    if (entry.value("type", "") != "compaction") {
      continue;
    }
    const auto index_it = entry.find("firstKeptEntryIndex");
    if (index_it == entry.end() || !index_it->is_number_integer()) {
      continue;
    }
    const std::int64_t index = index_it->get<std::int64_t>();
    entry.erase("firstKeptEntryIndex");
    // pi 的索引包含 header；pith 的 entries 不含 header。
    if (index >= 1 && static_cast<std::size_t>(index) <= entries.size()) {
      const Json& target = entries[static_cast<std::size_t>(index) - 1].first;
      if (const auto target_id = target.find("id");
          target_id != target.end() && target_id->is_string()) {
        entry["firstKeptEntryId"] = *target_id;
      }
    }
  }
}

// v2 → v3：hookMessage 角色改名为 custom。
void migrate_v2_to_v3(std::vector<std::pair<Json, std::string>>& entries) {
  for (auto& [entry, text] : entries) {
    (void)text;
    if (entry.value("type", "") != "message") {
      continue;
    }
    const auto message = entry.find("message");
    if (message == entry.end() || !message->is_object()) {
      continue;
    }
    if (message->value("role", "") == "hookMessage") {
      (*message)["role"] = "custom";
    }
  }
}

void warn_skipped(const std::filesystem::path& path, std::size_t line, std::string_view message) {
  const std::string path_text = pi::fs::to_utf8(path);
  std::fprintf(stderr, "pith: %s:%zu: %s，已跳过\n", path_text.c_str(), line,
               std::string{message}.c_str());
}

std::string sanitize_name(std::string name) {
  for (char& c : name) {
    if (c == '\r' || c == '\n') {
      c = ' ';
    }
  }
  std::size_t begin = 0;
  std::size_t end = name.size();
  while (begin < end && (name[begin] == ' ' || name[begin] == '\t')) {
    ++begin;
  }
  while (end > begin && (name[end - 1] == ' ' || name[end - 1] == '\t')) {
    --end;
  }
  return name.substr(begin, end - begin);
}

} // namespace

// pi 的 session id 是 UUID 形态（v7），这里生成 v4 即可，仅要求唯一。
std::string generate_session_id() {
  auto hex = [] {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    static thread_local std::uniform_int_distribution<std::uint32_t> dist{0, 0xFFFFu};
    char buf[5];
    std::snprintf(buf, sizeof(buf), "%04x", dist(rng));
    return std::string{buf, 4};
  };
  std::string id = hex() + hex();
  id += '-';
  id += hex();
  id += "-4";
  id += hex().substr(1);
  id += '-';
  id += "89ab"[std::random_device{}() % 4];
  id += hex().substr(1);
  id += '-';
  id += hex() + hex() + hex();
  return id;
}

SessionHeader Session::parse_header(const Json& raw, const std::filesystem::path& path) {
  if (!raw.is_object()) {
    throw std::runtime_error(describe(path, 1, "header 不是 JSON 对象"));
  }

  const auto type_it = raw.find("type");
  if (type_it == raw.end() || !type_it->is_string() || type_it->get<std::string>() != "session") {
    throw std::runtime_error(describe(path, 1, "首行不是 session header"));
  }

  // v1 没有 version 字段；其余版本必须是 1..kSessionVersion 的整数。
  int version = 1;
  if (const auto version_it = raw.find("version"); version_it != raw.end()) {
    if (!version_it->is_number_integer()) {
      throw std::runtime_error(describe(path, 1, "header 的 version 必须是整数"));
    }
    version = version_it->get<int>();
    if (version < 1 || version > kSessionVersion) {
      throw std::runtime_error(describe(path, 1,
                                        "不支持的会话版本 " + std::to_string(version) +
                                            "（支持 1.." + std::to_string(kSessionVersion) + "）"));
    }
  }

  SessionHeader header;
  header.version = version;

  header.id = require_string(raw, "id", path, 1);
  header.timestamp = require_string(raw, "timestamp", path, 1);
  header.cwd = require_string(raw, "cwd", path, 1);
  header.raw = raw;
  return header;
}

Session::Session(Session&& other) noexcept
    : path_(std::move(other.path_)), header_(std::move(other.header_)),
      leaf_id_(std::move(other.leaf_id_)), entries_(std::move(other.entries_)),
      index_(std::move(other.index_)), children_(std::move(other.children_)),
      out_(std::move(other.out_)) {}

Session& Session::operator=(Session&& other) noexcept {
  if (this != &other) {
    path_ = std::move(other.path_);
    header_ = std::move(other.header_);
    leaf_id_ = std::move(other.leaf_id_);
    entries_ = std::move(other.entries_);
    index_ = std::move(other.index_);
    children_ = std::move(other.children_);
    out_ = std::move(other.out_);
  }
  return *this;
}

Session Session::load(const std::filesystem::path& path) {
  Session session;
  session.open_existing(path);
  return session;
}

void Session::open_existing(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw std::runtime_error(describe(path, 0, "无法打开会话文件"));
  }

  path_ = path;

  bool header_seen = false;
  std::size_t line_no = 0;
  std::vector<std::pair<Json, std::string>> pending;
  std::string line;
  // 崩溃可能留下“没有换行且不是合法 JSON”的半行。记录最后一个完整行的
  // 结束位置，加载后把损坏尾巴截掉，避免它永久留在文件里反复告警/被复制。
  std::streampos good_end = 0;
  std::optional<std::uintmax_t> truncate_at;

  while (std::getline(in, line)) {
    const bool terminated = !in.eof();
    if (terminated) {
      good_end = in.tellg();
    }
    ++line_no;
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.empty()) {
      continue;
    }

    Json raw;
    try {
      raw = Json::parse(line);
    } catch (const std::exception& e) {
      if (!header_seen) {
        throw std::runtime_error(
            describe(path, line_no, std::string{"header JSON 解析失败: "} + e.what()));
      }
      warn_skipped(path, line_no, "JSON 解析失败");
      if (!terminated && !truncate_at.has_value() && good_end != std::streampos(0)) {
        truncate_at = static_cast<std::uintmax_t>(static_cast<std::streamoff>(good_end));
      }
      continue;
    }

    if (!header_seen) {
      header_ = parse_header(raw, path);
      header_seen = true;
      continue;
    }

    if (!raw.is_object()) {
      warn_skipped(path, line_no, "entry 不是 JSON 对象");
      continue;
    }
    pending.emplace_back(std::move(raw), line);
  }
  in.close();

  if (!header_seen) {
    throw std::runtime_error(describe(path, 0, "空文件或缺少 session header"));
  }

  bool migrated = false;
  if (header_.version < kSessionVersion) {
    if (header_.version < 2) {
      migrate_v1_to_v2(pending);
    }
    if (header_.version < 3) {
      migrate_v2_to_v3(pending);
    }
    header_.version = kSessionVersion;
    header_.raw["version"] = kSessionVersion;
    migrated = true;
  }

  // 先落盘迁移结果，再建立索引；否则 v1 会话会被继续追加 v3 entry。
  if (migrated) {
    // 用 path 自身的 operator+= 追加后缀：避免 path::string() 在 C++26
    // 已被弃用（GCC 17 起 -Werror 会直接失败），也避免 locale 转换。
    std::filesystem::path temp = path;
    temp += ".migrating";
    {
      std::ofstream out(temp, std::ios::binary | std::ios::trunc);
      if (!out) {
        throw std::runtime_error(describe(path, 0, "无法写入迁移后的会话文件"));
      }
      out << dump_json(header_.raw) << '\n';
      for (const auto& [entry, text] : pending) {
        (void)text;
        out << dump_json(entry) << '\n';
      }
      out.flush();
      if (!out) {
        throw std::runtime_error(describe(path, 0, "写入迁移后的会话文件失败"));
      }
    }
    std::error_code rename_ec;
    std::filesystem::rename(temp, path, rename_ec);
    if (rename_ec) {
      throw std::runtime_error(describe(path, 0, "替换迁移后的会话文件失败: " +
                                                   rename_ec.message()));
    }
  }

  for (auto& [raw, text] : pending) {
    const auto type_it = raw.find("type");
    if (type_it == raw.end() || !type_it->is_string() ||
        type_it->get_ref<const std::string&>().empty()) {
      warn_skipped(path, 0, "entry 缺少非空 type");
      continue;
    }

    const auto id_it = raw.find("id");
    if (id_it == raw.end() || !id_it->is_string() || id_it->get_ref<const std::string&>().empty()) {
      warn_skipped(path, 0, "entry 缺少非空 id");
      continue;
    }
    const std::string id = id_it->get<std::string>();
    if (index_.contains(id)) {
      warn_skipped(path, 0, "重复的 entry id: " + id);
      continue;
    }

    if (const auto parent_it = raw.find("parentId");
        parent_it != raw.end() && parent_it->is_string()) {
      const std::string parent = parent_it->get<std::string>();
      if (!index_.contains(parent)) {
        // pi 容忍孤儿：保留 entry，分支回溯到它时自然停止。
        const std::string path_text = pi::fs::to_utf8(path);
        std::fprintf(stderr, "pith: %s: parentId 指向不存在的 entry: %s（保留为孤立分支）\n",
                     path_text.c_str(), parent.c_str());
      }
    }

    std::string entry_text = migrated ? dump_json(raw) : std::move(text);
    index_entry(Entry{std::move(raw), std::move(entry_text)});
  }

  // 崩溃可能留下没有换行的尾部；补齐后再以追加模式打开，避免下一条 entry 粘行。
  if (truncate_at.has_value()) {
    std::error_code truncate_ec;
    std::filesystem::resize_file(path, *truncate_at, truncate_ec);
  }
  {
    std::ifstream tail(path, std::ios::binary | std::ios::ate);
    if (tail && tail.tellg() > 0) {
      tail.seekg(-1, std::ios::end);
      char last = '\0';
      tail.get(last);
      if (last != '\n') {
        std::ofstream fix(path, std::ios::binary | std::ios::app);
        fix.put('\n');
        fix.flush();
      }
    }
  }

  out_.open(path, std::ios::binary | std::ios::app);
  if (!out_) {
    throw std::runtime_error(describe(path, 0, "无法以追加模式打开会话文件"));
  }
}

Session Session::create(const std::filesystem::path& path, std::string cwd, std::string id) {
  Session session;
  session.create_at(path, std::move(cwd), std::move(id));
  return session;
}

void Session::create_at(const std::filesystem::path& path, std::string cwd, std::string id) {
  std::error_code ec;
  if (std::filesystem::exists(path, ec)) {
    throw std::runtime_error(describe(path, 0, "会话文件已存在"));
  }
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      throw std::runtime_error(describe(path, 0, "无法创建目录: " + ec.message()));
    }
  }

  path_ = path;

  Json header = Json::object();
  header["type"] = "session";
  header["version"] = kSessionVersion;
  header["id"] = id.empty() ? generate_session_id() : std::move(id);
  header["timestamp"] = utc_timestamp_now();
  header["cwd"] = pi::fs::to_generic_utf8(pi::fs::from_utf8(cwd));

  header_ = parse_header(header, path);

  out_.open(path, std::ios::binary | std::ios::trunc);
  if (!out_) {
    throw std::runtime_error(describe(path, 0, "无法创建会话文件"));
  }
  write_line(dump_json(header));
}

void Session::switch_to(const std::filesystem::path& path, std::string cwd, std::string id) {
  if (path == path_ && !header_.id.empty()) {
    return;
  }
  if (out_.is_open()) {
    out_.close();
  }
  path_.clear();
  header_ = SessionHeader{};
  entries_.clear();
  index_.clear();
  children_.clear();
  leaf_id_.clear();

  std::error_code ec;
  if (std::filesystem::exists(path, ec)) {
    open_existing(path);
  } else {
    create_at(path, std::move(cwd), std::move(id));
  }
}

void Session::create_branched_session(const std::filesystem::path& destination,
                                      std::string_view leaf_id, std::filesystem::path cwd) const {
  const auto path_entries = branch(leaf_id);
  if (path_entries.empty()) {
    throw std::runtime_error("分支 leaf 不存在: " + std::string{leaf_id});
  }
  std::error_code ec;
  if (std::filesystem::exists(destination, ec)) {
    throw std::runtime_error(describe(destination, 0, "会话文件已存在"));
  }
  if (destination.has_parent_path()) {
    std::filesystem::create_directories(destination.parent_path(), ec);
    if (ec) {
      throw std::runtime_error("无法创建目录: " + ec.message());
    }
  }

  Json header = Json::object();
  header["type"] = "session";
  header["version"] = kSessionVersion;
  header["id"] = generate_session_id();
  header["timestamp"] = utc_timestamp_now();
  header["cwd"] = pi::fs::to_generic_utf8(cwd);

  std::ofstream out(destination, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error(describe(destination, 0, "无法创建会话文件"));
  }
  out << dump_json(header) << '\n';
  for (const Entry* entry : path_entries) {
    out.write(entry->raw_text().data(), static_cast<std::streamsize>(entry->raw_text().size()));
    out << '\n';
  }
  out.flush();
  if (!out) {
    throw std::runtime_error(describe(destination, 0, "写入会话文件失败"));
  }
}

void Session::index_entry(Entry entry) {
  const std::string id{entry.id()};
  std::optional<std::string> parent;
  if (const auto p = entry.parent_id()) {
    parent = std::string{*p};
  }

  const std::size_t idx = entries_.size();
  entries_.push_back(std::move(entry));
  index_.emplace(id, idx);
  if (parent) {
    children_[*parent].push_back(idx);
  }
  leaf_id_ = id;
}

void Session::write_line(std::string_view line) {
  if (!out_.is_open()) {
    throw std::runtime_error(describe(path_, 0, "会话文件未打开"));
  }
  out_.write(line.data(), static_cast<std::streamsize>(line.size()));
  out_ << '\n';
  out_.flush();
  if (!out_) {
    throw std::runtime_error(describe(path_, 0, "写入会话文件失败"));
  }
}

const Entry* Session::find(std::string_view id) const {
  const auto it = index_.find(std::string{id});
  if (it == index_.end()) {
    return nullptr;
  }
  return &entries_[it->second];
}

std::vector<const Entry*> Session::children(std::string_view id) const {
  std::vector<const Entry*> out;
  const auto it = children_.find(std::string{id});
  if (it == children_.end()) {
    return out;
  }
  out.reserve(it->second.size());
  for (const std::size_t idx : it->second) {
    out.push_back(&entries_[idx]);
  }
  return out;
}

std::optional<std::string_view> Session::active_leaf() const noexcept {
  if (!leaf_id_.empty()) {
    return leaf_id_;
  }
  if (entries_.empty()) {
    return std::nullopt;
  }
  return entries_.back().id();
}

bool Session::set_leaf(std::string_view id) {
  if (id.empty() || !index_.contains(std::string{id})) {
    return false;
  }
  leaf_id_ = std::string{id};
  return true;
}

std::vector<const Entry*> Session::branch(std::string_view leaf_id) const {
  std::vector<const Entry*> reversed;
  const Entry* cursor = find(leaf_id);
  while (cursor != nullptr) {
    reversed.push_back(cursor);
    const auto parent = cursor->parent_id();
    if (!parent) {
      break;
    }
    cursor = find(*parent);
  }
  return {reversed.rbegin(), reversed.rend()};
}

std::vector<const Entry*> Session::active_branch() const {
  const auto leaf = active_leaf();
  if (!leaf) {
    return {};
  }
  return branch(*leaf);
}

std::vector<const Entry*> Session::context_path() const {
  const std::vector<const Entry*> branch = active_branch();
  std::size_t compaction_index = branch.size();
  for (std::size_t i = 0; i < branch.size(); ++i) {
    if (branch[i]->is("compaction")) {
      compaction_index = i;
    }
  }
  if (compaction_index >= branch.size()) {
    return branch;
  }

  const auto& compaction = branch[compaction_index];
  const auto first_kept = compaction->raw().find("firstKeptEntryId");
  if (first_kept == compaction->raw().end() || !first_kept->is_string()) {
    // 没有 firstKeptEntryId：按“摘要已覆盖此前历史”处理。
    std::vector<const Entry*> out;
    out.push_back(compaction);
    for (std::size_t i = compaction_index + 1; i < branch.size(); ++i) {
      const Entry* entry = branch[i];
      if (!(entry->is_message() && entry->message().role() == "system")) {
        out.push_back(entry);
      }
    }
    return out;
  }
  const std::string first_kept_id = first_kept->get<std::string>();

  std::vector<const Entry*> out;
  out.push_back(compaction);

  bool found = false;
  for (std::size_t i = 0; i < compaction_index; ++i) {
    const Entry* entry = branch[i];
    if (!found && entry->id() == first_kept_id) {
      found = true;
    }
    if (found && !(entry->is_message() && entry->message().role() == "system")) {
      out.push_back(entry);
    }
  }
  if (!found) {
    // firstKeptEntryId 指向不在当前分支上的 entry（fork/切分支/手工编辑）：
    // 保守地只保留摘要与压缩后的新 entry。回退整段历史会重新塞满上下文并
    // 触发溢出，等于压缩失效。
    for (std::size_t i = compaction_index + 1; i < branch.size(); ++i) {
      const Entry* entry = branch[i];
      if (!(entry->is_message() && entry->message().role() == "system")) {
        out.push_back(entry);
      }
    }
    return out;
  }

  for (std::size_t i = compaction_index + 1; i < branch.size(); ++i) {
    const Entry* entry = branch[i];
    if (!(entry->is_message() && entry->message().role() == "system")) {
      out.push_back(entry);
    }
  }
  return out;
}

std::vector<Json> Session::message_snapshot() const {
  std::lock_guard lock(mutex_);
  std::vector<Json> out;
  for (const auto& entry : entries_) {
    // 与 pi 的 get_messages 一致：不回放 system prompt。
    if (entry.is_message() && entry.message().role() != "system") {
      out.push_back(entry.message().raw());
    }
  }
  return out;
}

Session::Snapshot Session::snapshot() const {
  std::lock_guard lock(mutex_);
  Snapshot out;
  out.entries.assign(entries_.begin(), entries_.end());
  if (!leaf_id_.empty()) {
    out.leaf_id = leaf_id_;
  } else if (!entries_.empty()) {
    out.leaf_id = std::string{entries_.back().id()};
  }
  return out;
}

const Entry* Session::Snapshot::find(std::string_view id) const {
  const auto it = std::find_if(entries.begin(), entries.end(),
                               [&](const Entry& entry) { return entry.id() == id; });
  return it == entries.end() ? nullptr : &*it;
}

std::vector<const Entry*> Session::Snapshot::active_branch() const {
  std::unordered_map<std::string, const Entry*> by_id;
  by_id.reserve(entries.size());
  for (const auto& entry : entries) {
    by_id.emplace(std::string{entry.id()}, &entry);
  }

  std::string current;
  if (leaf_id) {
    current = *leaf_id;
  } else if (!entries.empty()) {
    current = std::string{entries.back().id()};
  }

  std::vector<const Entry*> path;
  while (!current.empty()) {
    const auto it = by_id.find(current);
    if (it == by_id.end()) {
      break;
    }
    path.push_back(it->second);
    const auto parent = it->second->parent_id();
    if (!parent) {
      break;
    }
    current = std::string{*parent};
  }
  std::reverse(path.begin(), path.end());
  return path;
}

std::string Session::Snapshot::session_name() const {
  for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
    if (!it->is("session_info")) {
      continue;
    }
    return sanitize_name(it->raw().value("name", ""));
  }
  return {};
}

std::string Session::Snapshot::last_assistant_text() const {
  const std::vector<const Entry*> branch = active_branch();
  for (auto it = branch.rbegin(); it != branch.rend(); ++it) {
    const Entry* entry = *it;
    if (entry == nullptr || !entry->is_message()) {
      continue;
    }
    const MessageView message = entry->message();
    if (message.role() != "assistant") {
      continue;
    }
    std::string text = message.text();
    if (!text.empty()) {
      return text;
    }
  }
  return {};
}

std::vector<Json> Session::usage_snapshot() const {
  std::lock_guard lock(mutex_);
  std::vector<Json> out;
  for (const auto& entry : entries_) {
    const Json* usage = nullptr;
    if (entry.is_message()) {
      const MessageView message = entry.message();
      if (message.role() == "assistant") {
        const auto it = message.raw().find("usage");
        if (it != message.raw().end() && it->is_object()) {
          usage = &*it;
        }
      }
    } else if (entry.is("compaction") || entry.is("branch_summary") || entry.is("usage")) {
      const auto it = entry.raw().find("usage");
      if (it != entry.raw().end() && it->is_object()) {
        usage = &*it;
      }
    }
    if (usage != nullptr) {
      out.push_back(*usage);
    }
  }
  return out;
}

std::string Session::last_assistant_text() const {
  std::lock_guard lock(mutex_);
  std::string current = leaf_id_;
  if (current.empty() && !entries_.empty()) {
    current = std::string{entries_.back().id()};
  }

  std::vector<const Entry*> path;
  while (!current.empty()) {
    const auto it = index_.find(current);
    if (it == index_.end()) {
      break;
    }
    const Entry& entry = entries_[it->second];
    path.push_back(&entry);
    const auto parent = entry.parent_id();
    if (!parent) {
      break;
    }
    current = std::string{*parent};
  }

  for (auto it = path.rbegin(); it != path.rend(); ++it) {
    const Entry* entry = *it;
    if (entry == nullptr || !entry->is_message()) {
      continue;
    }
    const MessageView message = entry->message();
    if (message.role() != "assistant") {
      continue;
    }
    std::string text = message.text();
    if (!text.empty()) {
      return text;
    }
  }
  return {};
}

std::string last_assistant_text(const Session& session) {
  return session.last_assistant_text();
}

std::size_t Session::message_count() const {
  std::lock_guard lock(mutex_);
  std::size_t count = 0;
  for (const auto& entry : entries_) {
    // 与 pi 一致：system prompt 不计入会话消息数。
    if (entry.is_message() && entry.message().role() != "system") {
      ++count;
    }
  }
  return count;
}

std::string Session::append(Json draft) {
  std::lock_guard lock(mutex_);
  if (!draft.is_object()) {
    throw std::runtime_error(describe(path_, 0, "append 的 draft 必须是 JSON 对象"));
  }

  const std::string type = require_string(draft, "type", path_, 0);

  std::string id;
  if (const auto it = draft.find("id"); it != draft.end()) {
    id = require_string(draft, "id", path_, 0);
    if (index_.contains(id)) {
      throw std::runtime_error(describe(path_, 0, "重复的 entry id: " + id));
    }
  } else {
    do {
      id = generate_entry_id();
    } while (index_.contains(id));
  }

  std::optional<std::string> parent;
  if (const auto it = draft.find("parentId"); it != draft.end()) {
    if (it->is_string()) {
      parent = it->get<std::string>();
      if (!index_.contains(*parent)) {
        throw std::runtime_error(describe(path_, 0, "parentId 指向不存在的 entry: " + *parent));
      }
    } else if (!it->is_null()) {
      throw std::runtime_error(describe(path_, 0, "parentId 必须是字符串或 null"));
    }
  } else if (const auto leaf = active_leaf()) {
    parent = std::string{*leaf};
  }

  std::string timestamp;
  if (const auto it = draft.find("timestamp"); it != draft.end() && it->is_string()) {
    timestamp = it->get<std::string>();
  } else {
    timestamp = utc_timestamp_now();
  }

  // 固定关键字段顺序，与 pi 的输出保持一致。
  Json out = Json::object();
  out["type"] = type;
  out["id"] = id;
  out["parentId"] = parent ? Json(*parent) : Json(nullptr);
  out["timestamp"] = std::move(timestamp);
  for (auto& [key, value] : draft.items()) {
    if (key == "type" || key == "id" || key == "parentId" || key == "timestamp") {
      continue;
    }
    out[key] = std::move(value);
  }

  const std::string line = dump_json(out);
  write_line(line);
  index_entry(Entry{std::move(out), line});
  return id;
}

std::string Session::append_message(Json message, std::optional<std::string> parent_id) {
  Json draft = Json::object();
  if (parent_id) {
    draft["parentId"] = std::move(*parent_id);
  }
  draft["type"] = "message";
  draft["message"] = std::move(message);
  return append(std::move(draft));
}

std::string Session::append_model_change(std::string provider, std::string model_id,
                                         std::optional<std::string> parent_id) {
  Json draft = Json::object();
  if (parent_id) {
    draft["parentId"] = std::move(*parent_id);
  }
  draft["type"] = "model_change";
  draft["provider"] = std::move(provider);
  draft["modelId"] = std::move(model_id);
  return append(std::move(draft));
}

std::string Session::append_thinking_level(std::string level,
                                           std::optional<std::string> parent_id) {
  Json draft = Json::object();
  if (parent_id) {
    draft["parentId"] = std::move(*parent_id);
  }
  draft["type"] = "thinking_level_change";
  draft["thinkingLevel"] = std::move(level);
  return append(std::move(draft));
}

std::string Session::append_custom(std::string custom_type, Json data,
                                   std::optional<std::string> parent_id) {
  Json draft = Json::object();
  if (parent_id) {
    draft["parentId"] = std::move(*parent_id);
  }
  draft["type"] = "custom";
  draft["customType"] = std::move(custom_type);
  draft["data"] = std::move(data);
  return append(std::move(draft));
}

std::string Session::append_session_info(std::string name, std::optional<std::string> parent_id) {
  Json draft = Json::object();
  if (parent_id) {
    draft["parentId"] = std::move(*parent_id);
  }
  draft["type"] = "session_info";
  draft["name"] = sanitize_name(std::move(name));
  return append(std::move(draft));
}

std::string Session::session_name() const {
  std::lock_guard lock(mutex_);
  for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
    if (!it->is("session_info")) {
      continue;
    }
    return sanitize_name(it->raw().value("name", ""));
  }
  return {};
}

std::optional<std::string> Session::read_session_name(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  std::string latest;
  bool found = false;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) {
      continue;
    }
    try {
      const Json entry = Json::parse(line);
      if (entry.value("type", "") == "session_info") {
        latest = sanitize_name(entry.value("name", ""));
        found = true;
      }
    } catch (const std::exception&) {
      continue;
    }
  }
  if (!found) {
    return std::nullopt;
  }
  return latest;
}

std::string Session::append_usage(std::string kind, std::string provider, std::string model,
                                  Json usage, std::optional<std::string> parent_id) {
  Json draft = Json::object();
  if (parent_id) {
    draft["parentId"] = std::move(*parent_id);
  }
  draft["type"] = "usage";
  draft["kind"] = std::move(kind);
  draft["provider"] = std::move(provider);
  draft["model"] = std::move(model);
  draft["usage"] = std::move(usage);
  return append(std::move(draft));
}

std::string Session::append_branch_summary(std::string summary, std::string from_id,
                                           std::optional<std::string> parent_id, Json usage) {
  Json draft = Json::object();
  if (parent_id) {
    draft["parentId"] = std::move(*parent_id);
  }
  draft["type"] = "branch_summary";
  draft["fromId"] = std::move(from_id);
  draft["summary"] = std::move(summary);
  if (!usage.empty()) {
    draft["usage"] = std::move(usage);
  }
  return append(std::move(draft));
}

std::string Session::append_compaction(std::string summary, std::string first_kept_entry_id,
                                       std::int64_t tokens_before, Json usage,
                                       std::optional<std::string> parent_id, Json details) {
  if (!find(first_kept_entry_id)) {
    throw std::runtime_error(
        describe(path_, 0, "firstKeptEntryId 指向不存在的 entry: " + first_kept_entry_id));
  }
  Json draft = Json::object();
  if (parent_id) {
    draft["parentId"] = std::move(*parent_id);
  }
  draft["type"] = "compaction";
  draft["firstKeptEntryId"] = std::move(first_kept_entry_id);
  draft["tokensBefore"] = tokens_before;
  draft["usage"] = std::move(usage);
  draft["summary"] = std::move(summary);
  if (!details.empty()) {
    draft["details"] = std::move(details);
  }
  return append(std::move(draft));
}

} // namespace pi::session
