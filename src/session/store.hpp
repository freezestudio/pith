#pragma once

// JSONL 会话存储（pi session format v3）。
//
// 文件布局：
//   第 1 行  {"type":"session","version":3,"id":...,"timestamp":...,"cwd":...}
//   其余行     entry 对象，id/parentId 构成树
//
// 写入策略：append-only。每条 entry 落盘并 flush 后才进入内存索引，
// 保证进程崩溃时文件前缀仍然合法。父节点必须先于子节点出现（pi 的
// 写入方式如此），加载时据此校验，天然排除环。
//
// 兼容策略：entry 的原始 JSON 完整保留（含未识别字段与未知 type），
// 重新写出时逐字节一致。业务层只读需要理解的部分。

#include "session/entry.hpp"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pi::session {

class Session;

// 活跃分支上最后一条有文本的 assistant 消息；没有时返回空字符串。
[[nodiscard]] std::string last_assistant_text(const Session& session);

// 生成 session header 的 UUID（v4 形态，仅要求唯一）。
[[nodiscard]] std::string generate_session_id();

struct SessionHeader {
  int version = 0;
  std::string id;
  std::string timestamp;
  std::string cwd;
  // 原始 header，保留未来新增字段。
  Json raw;
};

class Session {
public:
  // 加载已有会话文件，并打开追加句柄。
  // 格式错误抛出 std::runtime_error（消息含文件路径与行号）。
  [[nodiscard]] static Session load(const std::filesystem::path& path);

  // 新建会话文件（父目录自动创建，已存在则报错），写入 header。
  [[nodiscard]] static Session create(const std::filesystem::path& path, std::string cwd,
                                      std::string id = {});

  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  // 互斥量使默认移动失效；移动只用于构造阶段（单线程）。
  Session(Session&& other) noexcept;
  Session& operator=(Session&& other) noexcept;
  ~Session() = default;

  [[nodiscard]] const SessionHeader& header() const noexcept { return header_; }
  [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
  [[nodiscard]] const std::deque<Entry>& entries() const noexcept { return entries_; }
  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
  [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }

  [[nodiscard]] const Entry* find(std::string_view id) const;

  // 切换当前 leaf（不修改文件）；下一次 append 会从该节点分叉。
  bool set_leaf(std::string_view id);

  // 按文件顺序返回直接子节点。
  [[nodiscard]] std::vector<const Entry*> children(std::string_view id) const;

  // 活跃分支的末端 = 文件中最后一条 entry（append-only 语义）。
  [[nodiscard]] std::optional<std::string_view> active_leaf() const noexcept;

  // 跨线程读取的一致性快照：复制全部 entry 与当前 leaf。
  //
  // entries()/active_branch() 返回内部引用，只适合单线程（CLI/TUI 主循环）。
  // RPC、HTML 导出等会与 agent 写线程并发的路径必须使用 snapshot()，
  // 否则会与 append() 对 deque/leaf 的修改形成数据竞争。
  struct Snapshot {
    std::vector<Entry> entries;
    std::optional<std::string> leaf_id;

    [[nodiscard]] const Entry* find(std::string_view id) const;
    [[nodiscard]] std::vector<const Entry*> active_branch() const;
    [[nodiscard]] std::string session_name() const;
    [[nodiscard]] std::string last_assistant_text() const;
  };

  [[nodiscard]] Snapshot snapshot() const;

  // 从根到指定 entry 的路径；id 不存在时返回空。
  [[nodiscard]] std::vector<const Entry*> branch(std::string_view leaf_id) const;

  [[nodiscard]] std::vector<const Entry*> active_branch() const;

  // 应用最新 compaction 后的有效上下文路径：
  // compaction entry → firstKeptEntryId 起的保留项 → compaction 之后的项。
  // 没有 compaction 时等价于 active_branch()。system message 保留给调用方过滤。
  [[nodiscard]] std::vector<const Entry*> context_path() const;

  // 线程安全快照：复制全部 message entry 的原始 message 对象。
  // 供 RPC 等跨线程读取；普通访问器仍假设单线程。
  [[nodiscard]] std::vector<Json> message_snapshot() const;

  // 线程安全快照：所有消耗 token 的 usage 对象（assistant message、
  // compaction、branch_summary），顺序与文件一致。用于 token/cost 汇总。
  [[nodiscard]] std::vector<Json> usage_snapshot() const;
  [[nodiscard]] std::size_t message_count() const;

  // 追加一条 entry。
  //   - draft 必须是非空对象且含字符串 type；
  //   - draft 自带 id 时沿用（不可与已有 id 重复），否则生成；
  //   - draft 显式含 parentId 时以其为准（可为 null = 新建根）；
  //     不含时挂到当前 leaf；
  //   - 缺少 timestamp 时补当前 UTC 时间。
  // 返回新 entry 的 id。写盘失败抛 std::runtime_error。
  //
  // 注意：append 会使先前取得的 Entry 指针失效。
  std::string append(Json draft);

  std::string append_message(Json message, std::optional<std::string> parent_id = std::nullopt);

  std::string append_model_change(std::string provider, std::string model_id,
                                  std::optional<std::string> parent_id = std::nullopt);

  std::string append_thinking_level(std::string level,
                                    std::optional<std::string> parent_id = std::nullopt);

  std::string append_custom(std::string custom_type, Json data,
                            std::optional<std::string> parent_id = std::nullopt);

  // 会话显示名（最新 session_info；空字符串表示显式清除）。
  std::string append_session_info(std::string name,
                                  std::optional<std::string> parent_id = std::nullopt);
  [[nodiscard]] std::string session_name() const;
  // 活跃分支上最后一条有文本的 assistant 消息（线程安全）。
  [[nodiscard]] std::string last_assistant_text() const;
  // 不打开追加句柄，读取 JSONL 中最新 session_info 的名称。
  [[nodiscard]] static std::optional<std::string>
  read_session_name(const std::filesystem::path& path);

  // 原地切换到另一个会话文件（存在则加载，不存在则创建）。失败抛异常。
  void switch_to(const std::filesystem::path& path, std::string cwd = {}, std::string id = {});

  // 把当前会话中 root→leaf 的路径导出为新的会话文件（保留 entry 原文）。
  void create_branched_session(const std::filesystem::path& destination, std::string_view leaf_id,
                               std::filesystem::path cwd) const;

  // 分支摘要：挂在 target 节点下，成为新的 leaf；summary 可为空字符串。
  // 非消息 usage 条目（如 cache_warm），与 pi 的 UsageEntry 兼容。
  std::string append_usage(std::string kind, std::string provider, std::string model, Json usage,
                           std::optional<std::string> parent_id = std::nullopt);

  std::string append_branch_summary(std::string summary, std::string from_id,
                                    std::optional<std::string> parent_id = std::nullopt,
                                    Json usage = Json::object());

  // compaction 只记录摘要与保留边界，原始 entry 永久保留。
  std::string append_compaction(std::string summary, std::string first_kept_entry_id,
                                std::int64_t tokens_before, Json usage = Json::object(),
                                std::optional<std::string> parent_id = std::nullopt,
                                Json details = Json::object());

private:
  Session() = default;

  [[nodiscard]] static SessionHeader parse_header(const Json& raw,
                                                  const std::filesystem::path& path);

  void index_entry(Entry entry);
  void write_line(std::string_view line);
  void open_existing(const std::filesystem::path& path);
  void create_at(const std::filesystem::path& path, std::string cwd, std::string id);

  std::filesystem::path path_;
  SessionHeader header_;
  std::string leaf_id_;
  std::deque<Entry> entries_;
  std::unordered_map<std::string, std::size_t> index_;
  std::unordered_map<std::string, std::vector<std::size_t>> children_;
  std::ofstream out_;
  mutable std::mutex mutex_;
};

} // namespace pi::session
