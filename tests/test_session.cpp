#include "session/store.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

template <class F> bool throws_runtime_error(F&& fn) {
  try {
    fn();
  } catch (const std::runtime_error&) {
    return true;
  } catch (...) {
    return false;
  }
  return false;
}

void write_file(const std::filesystem::path& path, std::string_view body) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << body;
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pith-session-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }

  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
};

// 与 pi 1.5.2 实际输出同构的最小会话：header + 线性树 + 四类 entry。
constexpr const char* kFixture =
    R"({"type":"session","version":3,"id":"01a1aed5-6e5b-74c5-9aad-ad036a2d361a","timestamp":"2026-11-13T08:00:00.000Z","cwd":"/tmp/demo"})"
    "\n"
    R"({"type":"model_change","id":"b2170a90","parentId":null,"timestamp":"2026-11-13T08:00:00.100Z","provider":"deepseek","modelId":"deepseek-flash"})"
    "\n"
    R"({"type":"thinking_level_change","id":"9322b184","parentId":"b2170a90","timestamp":"2026-11-13T08:00:00.200Z","thinkingLevel":"high"})"
    "\n"
    R"({"type":"message","id":"41d4181d","parentId":"9322b184","timestamp":"2026-11-13T08:00:01.000Z","message":{"role":"user","content":[{"type":"text","text":"列出当前目录"}],"timestamp":1763020801000}})"
    "\n"
    R"({"type":"message","id":"5c1e2a77","parentId":"41d4181d","timestamp":"2026-11-13T08:00:02.000Z","message":{"role":"assistant","content":[{"type":"thinking","thinking":"需要调用 bash","thinkingSignature":"reasoning_content"},{"type":"toolCall","id":"call_00_abc","name":"bash","arguments":{"command":"ls -la"}}],"api":"openai-completions","provider":"deepseek","model":"deepseek-flash","usage":{"input":10,"output":20,"cacheRead":0,"cacheWrite":0,"reasoning":5,"totalTokens":35,"cost":{"input":0.001,"output":0.002,"cacheRead":0,"cacheWrite":0,"total":0.003}},"stopReason":"toolUse","timestamp":1763020802000}})"
    "\n"
    R"({"type":"message","id":"7d2b3c88","parentId":"5c1e2a77","timestamp":"2026-11-13T08:00:03.000Z","message":{"role":"toolResult","toolCallId":"call_00_abc","toolName":"bash","content":[{"type":"text","text":"total 0"}],"isError":false,"timestamp":1763020803000}})"
    "\n"
    R"({"type":"custom","customType":"demo-note","data":{"k":"v"},"id":"8e3f4d99","parentId":"7d2b3c88","timestamp":"2026-11-13T08:00:04.000Z"})"
    "\n";

void test_load_and_tree(const std::filesystem::path& dir) {
  const auto path = dir / "session.jsonl";
  write_file(path, kFixture);

  auto session = pi::session::Session::load(path);
  check(session.header().version == 3, "header version");
  check(session.header().cwd == "/tmp/demo", "header cwd");
  check(session.size() == 6, "入口数量");

  const auto leaf = session.active_leaf();
  check(leaf.has_value() && *leaf == "8e3f4d99", "active leaf = 最后一条 entry");

  const auto branch = session.active_branch();
  check(branch.size() == 6, "活跃分支长度");
  check(branch.front()->id() == "b2170a90", "活跃分支根");
  check(branch.back()->id() == "8e3f4d99", "活跃分支尾");

  const auto kids = session.children("41d4181d");
  check(kids.size() == 1 && kids[0]->id() == "5c1e2a77", "children 顺序");

  const auto* assistant = session.find("5c1e2a77");
  check(assistant != nullptr && assistant->is_message(), "assistant entry 查找");
  if (assistant != nullptr) {
    const auto msg = assistant->message();
    check(msg.role() == "assistant", "assistant role");
    check(msg.stop_reason().value_or("") == "toolUse", "assistant stopReason");
    check(msg.model().value_or("") == "deepseek-flash", "assistant model");
    check(msg.blocks().size() == 2, "assistant content 块数");
    if (msg.blocks().size() == 2) {
      check(msg.blocks()[0].type() == "thinking", "thinking 块类型");
      check(msg.blocks()[0].thinking() == "需要调用 bash", "thinking 文本");
      check(msg.blocks()[1].type() == "toolCall", "toolCall 块类型");
      check(msg.blocks()[1].tool_name() == "bash", "toolCall 名称");
      const auto* args = msg.blocks()[1].arguments();
      check(args != nullptr && args->value("command", "") == "ls -la", "toolCall 参数");
    }
    check(msg.text().empty(), "assistant 无 text 块");
  }

  const auto* result = session.find("7d2b3c88");
  check(result != nullptr, "toolResult entry 查找");
  if (result != nullptr) {
    const auto msg = result->message();
    check(msg.role() == "toolResult", "toolResult role");
    check(msg.tool_call_id().value_or("") == "call_00_abc", "toolCallId");
    check(msg.tool_name().value_or("") == "bash", "toolName");
    check(!msg.is_error(), "isError=false");
    check(msg.text() == "total 0", "toolResult 文本");
  }
}

void test_round_trip(const std::filesystem::path& dir) {
  const auto path = dir / "roundtrip.jsonl";
  write_file(path, kFixture);

  auto session = pi::session::Session::load(path);
  std::string rebuilt;
  for (const auto& entry : session.entries()) {
    rebuilt += entry.raw_text();
    rebuilt += '\n';
  }

  // header 也必须在 round-trip 中保持原样。
  const std::string expected = std::string{kFixture}.substr(std::string{kFixture}.find('\n') + 1);
  check(rebuilt == expected, "entry 逐字节 round-trip");
  check(session.header().raw.dump() ==
            std::string{kFixture}.substr(0, std::string{kFixture}.find('\n')),
        "header 逐字节 round-trip");
}

void test_append_and_reload(const std::filesystem::path& dir) {
  const auto path = dir / "append.jsonl";
  auto session = pi::session::Session::create(path, "/tmp/work");
  check(session.size() == 0, "新会话为空");
  check(session.header().version == 3, "新会话版本");
  check(session.header().id.size() == 36, "session id 为 UUID 形态");

  const auto root = session.append_model_change("deepseek", "deepseek-flash");
  check(session.find(root)->parent_id() == std::nullopt, "首条 entry 为根");

  auto user = pi::session::Json::parse(
      R"({"role":"user","content":[{"type":"text","text":"你好"}],"timestamp":1763020801000})");
  const auto user_id = session.append_message(std::move(user));
  check(session.find(user_id)->parent_id().value_or("") == root, "message 挂在 leaf");

  auto assistant = pi::session::Json::parse(
      R"({"role":"assistant","content":[{"type":"text","text":"你好"}],"stopReason":"stop"})");
  const auto asst_id = session.append_message(std::move(assistant));
  check(session.find(asst_id)->parent_id().value_or("") == user_id, "第二条 message 顺序挂接");

  auto reloaded = pi::session::Session::load(path);
  check(reloaded.size() == 3, "重载后 entry 数量");
  check(reloaded.header().id == session.header().id, "header 一致");
  check(reloaded.find(asst_id) != nullptr, "重载后能找到新 entry");
  const auto branch = reloaded.active_branch();
  check(branch.size() == 3 && branch.back()->id() == asst_id, "重载后活跃分支");
  check(pi::session::last_assistant_text(reloaded) == "你好", "last assistant text");
  check(pi::session::last_assistant_text(session) == "你好", "last assistant text 内存");
}

void test_session_name(const std::filesystem::path& dir) {
  const auto path = dir / "name.jsonl";
  auto session = pi::session::Session::create(path, "/tmp/work");
  check(session.session_name().empty(), "name: 默认空");
  check(!pi::session::Session::read_session_name(path).has_value(), "name: 无 session_info");

  session.append_session_info("  重构  认证模块 \n");
  check(session.session_name() == "重构  认证模块", "name: 去空白/换行");
  check(pi::session::Session::read_session_name(path).value_or("") == "重构  认证模块",
        "name: 静态读取");

  auto reloaded = pi::session::Session::load(path);
  check(reloaded.session_name() == "重构  认证模块", "name: 重载保留");

  reloaded.append_session_info("");
  check(reloaded.session_name().empty(), "name: 空字符串清除");
  check(pi::session::Session::read_session_name(path).value_or("x").empty(), "name: 静态读取清除");
}

void test_branch(const std::filesystem::path& dir) {
  const auto path = dir / "branch.jsonl";
  auto session = pi::session::Session::create(path, "/tmp/work");
  const auto root = session.append_model_change("deepseek", "deepseek-flash");
  auto first =
      pi::session::Json::parse(R"({"role":"user","content":[{"type":"text","text":"A"}]})");
  const auto first_id = session.append_message(std::move(first));

  // 从 root 再开一条分支，模拟在同一文件内回溯续写。
  auto second =
      pi::session::Json::parse(R"({"role":"user","content":[{"type":"text","text":"B"}]})");
  const auto second_id = session.append_message(std::move(second), root);

  check(session.children(root).size() == 2, "root 下两个分支");
  check(session.active_leaf().value_or("") == second_id, "活跃 leaf = 最后追加");
  check(session.active_branch().size() == 2, "新分支长度");
  check(session.branch(first_id).size() == 2, "旧分支仍可回溯");
  check(session.branch("no-such-id").empty(), "未知 id 返回空分支");

  // 返回旧分支继续写：显式 parentId 应恢复旧分支为活跃分支。
  auto third =
      pi::session::Json::parse(R"({"role":"user","content":[{"type":"text","text":"C"}]})");
  const auto third_id = session.append_message(std::move(third), first_id);
  check(session.active_branch().size() == 3, "旧分支续写后长度");
  check(session.active_branch().back()->id() == third_id, "旧分支续写后 leaf");

  auto reloaded = pi::session::Session::load(path);
  check(reloaded.children(root).size() == 2, "重载后分支结构保持");
  check(reloaded.active_branch().size() == 3, "重载后活跃分支");
}

void test_leaf_and_branch_summary(const std::filesystem::path& dir) {
  const auto path = dir / "leaf.jsonl";
  auto session = pi::session::Session::create(path, "/tmp/work");
  const auto root = session.append_model_change("deepseek", "deepseek-flash");
  auto user = [](std::string text) {
    return pi::session::Json{
        {"role", "user"},
        {"content",
         pi::session::Json::array({pi::session::Json{{"type", "text"}, {"text", text}}})},
        {"timestamp", 1}};
  };
  const auto a = session.append_message(user("A"), root);
  const auto c = session.append_message(user("C"));       // child of A
  const auto b = session.append_message(user("B"), root); // sibling branch

  check(session.find(c)->parent_id().value_or("") == a, "leaf: C 挂在 A");
  check(session.active_leaf().value_or("") == b, "leaf: 默认最后写入");
  check(session.set_leaf(a), "leaf: 切换到 A");
  const auto branch_a = session.active_branch();
  check(branch_a.size() == 2 && branch_a[1]->id() == a, "leaf: 切换后活跃分支");
  check(!session.set_leaf("missing"), "leaf: 未知 id 失败");

  const auto summary = session.append_branch_summary("abandoned B", b, a);
  check(session.active_leaf().value_or("") == summary, "leaf: summary 成为新 leaf");
  const auto branch_summary = session.active_branch();
  check(branch_summary.size() == 3 && branch_summary[2]->is("branch_summary"),
        "leaf: branch_summary 挂在目标下");

  auto reloaded = pi::session::Session::load(path);
  check(reloaded.active_leaf().value_or("") == summary, "leaf: 重载保持最后 entry");
  const auto path_after = reloaded.context_path();
  check(path_after.size() == 3 && path_after[2]->is("branch_summary"),
        "leaf: context_path 包含 branch_summary");
}

void test_switch_and_branched(const std::filesystem::path& dir) {
  const auto path_a = dir / "switch-a.jsonl";
  const auto path_b = dir / "switch-b.jsonl";
  auto session = pi::session::Session::create(path_a, "/tmp/work");
  const auto root = session.append_model_change("deepseek", "deepseek-flash");
  auto user = [](std::string text) {
    return pi::session::Json{
        {"role", "user"},
        {"content",
         pi::session::Json::array({pi::session::Json{{"type", "text"}, {"text", text}}})},
        {"timestamp", 1}};
  };
  const auto a = session.append_message(user("A"));
  const auto c = session.append_message(user("C"));

  session.switch_to(path_b, "/tmp/work");
  check(session.path() == path_b, "switch: 新路径");
  check(session.size() == 0, "switch: 新会话为空");
  session.append_message(user("B"));

  session.switch_to(path_a);
  check(session.path() == path_a && session.size() == 3, "switch: 切回旧会话");
  check(session.active_leaf().value_or("") == c, "switch: 旧 leaf 保持");

  const auto branched = dir / "branched.jsonl";
  session.create_branched_session(branched, c, "/tmp/work");
  auto loaded = pi::session::Session::load(branched);
  const auto branch = loaded.active_branch();
  check(branch.size() == 3, "branched: root+A+C");
  check(branch[1]->id() == a && branch[2]->id() == c, "branched: 内容");
  check(loaded.header().id != session.header().id, "branched: 新 session id");
  check(loaded.session_name().empty(), "branched: 无额外 session_info");
}

void test_compaction(const std::filesystem::path& dir) {
  const auto path = dir / "compact.jsonl";
  auto session = pi::session::Session::create(path, "/tmp/work");
  const auto root = session.append_model_change("deepseek", "deepseek-flash");
  const auto id = session.append_compaction("摘要", root, 108886,
                                            pi::session::Json::parse(R"({"input":39026})"));
  const auto* entry = session.find(id);
  check(entry != nullptr && entry->is("compaction"), "compaction entry");
  check(entry->first_kept_entry_id().value_or("") == root, "firstKeptEntryId");
  check(entry->raw().value("tokensBefore", 0) == 108886, "tokensBefore");

  const auto missing = dir / "compact-bad.jsonl";
  auto other = pi::session::Session::create(missing, "/tmp/work");
  other.append_model_change("deepseek", "deepseek-flash");
  check(throws_runtime_error([&] { other.append_compaction("摘要", "deadbeef", 1); }),
        "firstKeptEntryId 不存在时报错");
}

void test_compaction_fallback(const std::filesystem::path& dir) {
  const auto path = dir / "compact-fallback.jsonl";
  std::string parent;
  {
    auto session = pi::session::Session::create(path, "/tmp/work", "compact-fallback");
    session.append_message(pi::session::Json{{"role", "user"}, {"content", "old"}});
    session.append_message(pi::session::Json{{"role", "assistant"}, {"content", "old-reply"}});
    parent = session.append_message(pi::session::Json{{"role", "user"}, {"content", "pre"}});
  }
  {
    // 手工写入 firstKeptEntryId 失效的 compaction（分支切换/手工编辑会出现）。
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out << R"({"type":"compaction","id":"comp-ghost","parentId":")" << parent
        << R"(","timestamp":"2026-01-01T00:00:00Z","summary":"SUMMARY","firstKeptEntryId":"ghost","tokensBefore":1})"
        << '\n';
  }
  auto loaded = pi::session::Session::load(path);
  const auto context = loaded.context_path();
  check(context.size() == 1 && context[0]->is("compaction"),
        "compaction fallback: 失效时只保留摘要，不回退整段历史");

  loaded.append_message(pi::session::Json{{"role", "user"}, {"content", "post"}});
  const auto after = loaded.context_path();
  check(after.size() == 2 && after[0]->is("compaction") && !after[1]->is("compaction"),
        "compaction fallback: 压缩后的新 entry 仍保留");
}

void test_truncated_tail(const std::filesystem::path& dir) {
  const auto path = dir / "truncated-tail.jsonl";
  {
    auto session = pi::session::Session::create(path, "/tmp/work", "truncated-tail");
    session.append_message(pi::session::Json{{"role", "user"}, {"content", "keep"}});
  }
  {
    // 模拟崩溃：末尾留下没有换行、也不完整的 JSON 半行。
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out << R"({"type":"message","id":"half")";
  }
  auto loaded = pi::session::Session::load(path);
  check(loaded.entries().size() == 1, "truncated tail: 只保留完整 entry");

  std::ifstream in(path, std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  check(text.find("half") == std::string::npos, "truncated tail: 损坏半行已从文件截掉");
  check(!text.empty() && text.back() == '\n', "truncated tail: 文件以换行结束");
}

void test_usage_snapshot(const std::filesystem::path& dir) {
  const auto path = dir / "usage.jsonl";
  auto session = pi::session::Session::create(path, "/tmp/work");
  session.append_message(pi::session::Json{
      {"role", "user"},
      {"content", pi::session::Json::array({pi::session::Json{{"type", "text"}, {"text", "hi"}}})},
      {"timestamp", 1}});
  session.append_message(pi::session::Json{
      {"role", "assistant"},
      {"content", pi::session::Json::array({pi::session::Json{{"type", "text"}, {"text", "ok"}}})},
      {"usage", pi::session::Json{{"input", 10}, {"output", 2}, {"cost", {{"total", 0.5}}}}},
      {"timestamp", 2}});

  const auto compaction =
      session.append_compaction("摘要", std::string{session.active_leaf().value_or("")}, 100,
                                pi::session::Json{{"input", 30}, {"cost", {{"total", 0.25}}}});
  check(!compaction.empty(), "usage: compaction 写入");
  session.append_branch_summary("分支摘要", compaction, std::nullopt,
                                pi::session::Json{{"output", 7}, {"cost", {{"total", 0.125}}}});
  session.append_usage("cache_warm", "deepseek", "deepseek-flash",
                       pi::session::Json{{"input", 5}, {"cost", {{"total", 0.0625}}}});

  const auto usage = session.usage_snapshot();
  check(usage.size() == 4, "usage: assistant/compaction/branch_summary/usage");
  if (usage.size() == 4) {
    check(usage[0].value("input", 0) == 10, "usage: assistant input");
    check(usage[1].value("input", 0) == 30, "usage: compaction input");
    check(usage[2].value("output", 0) == 7, "usage: branch summary output");
    double total = 0.0;
    for (const auto& item : usage) {
      total += item.value("cost", pi::session::Json::object()).value("total", 0.0);
    }
    check(usage[3].value("input", 0) == 5, "usage: cache_warm entry");
    check(total == 0.9375, "usage: 成本求和");
  }

  auto reloaded = pi::session::Session::load(path);
  check(reloaded.usage_snapshot().size() == 4, "usage: 重载后仍可汇总");
}

void test_snapshot(const std::filesystem::path& dir) {
  const auto path = dir / "snapshot.jsonl";
  auto session = pi::session::Session::create(path, "/tmp/work");
  session.append_message(pi::session::Json{
      {"role", "user"},
      {"content", pi::session::Json::array({pi::session::Json{{"type", "text"}, {"text", "hi"}}})},
      {"timestamp", 1}});
  const auto assistant_id = session.append_message(pi::session::Json{
      {"role", "assistant"},
      {"content", pi::session::Json::array({pi::session::Json{{"type", "text"}, {"text", "ok"}}})},
      {"timestamp", 2}});

  const auto snapshot = session.snapshot();
  check(snapshot.entries.size() == session.size(), "snapshot: entry 数量");
  check(snapshot.leaf_id && *snapshot.leaf_id == assistant_id, "snapshot: leaf");
  check(snapshot.find(assistant_id) != nullptr, "snapshot: find 命中");
  check(snapshot.find("missing") == nullptr, "snapshot: find 未命中");
  check(snapshot.active_branch().size() == 2, "snapshot: 活跃分支");
  check(snapshot.last_assistant_text() == "ok", "snapshot: 最后 assistant 文本");
  check(pi::session::last_assistant_text(session) == "ok", "snapshot: 自由函数走快照");

  session.append_session_info("快照会话");
  check(session.snapshot().session_name() == "快照会话", "snapshot: 会话名");
  // 快照是副本：后续 append 不影响旧快照。
  check(snapshot.entries.size() == 2, "snapshot: 旧快照不随 append 变化");
}

void test_entry_id_uniqueness(const std::filesystem::path& root) {
  const auto path = root / "entry-ids.jsonl";
  auto session = pi::session::Session::create(path, "/tmp/work", "id-session");
  std::set<std::string> ids;
  bool all_format = true;
  for (int i = 0; i < 2000; ++i) {
    const auto id = session.append_custom("id_test", pi::session::Json{{"n", i}});
    ids.insert(id);
    if (id.size() != 8 ||
        id.find_first_not_of("0123456789abcdef") != std::string::npos) {
      all_format = false;
    }
  }
  check(ids.size() == 2000, "entry id: 2000 次追加全部唯一");
  check(all_format, "entry id: 保持 pi 兼容的 8 位小写 hex");
  check(session.size() == 2000, "entry id: 会话条目数量正确");
}

void test_errors(const std::filesystem::path& dir) {
  const auto bad_header = dir / "bad-header.jsonl";
  write_file(bad_header, R"({"type":"not_session","version":3,"id":"x","timestamp":"t","cwd":"/"})"
                         "\n");
  check(throws_runtime_error([&] { (void)pi::session::Session::load(bad_header); }),
        "首行不是 session header 时报错");

  const auto version4 = dir / "v4.jsonl";
  write_file(version4, R"({"type":"session","version":4,"id":"x","timestamp":"t","cwd":"/"})"
                       "\n");
  check(throws_runtime_error([&] { (void)pi::session::Session::load(version4); }), "版本 4 报错");

  const auto dangling = dir / "dangling.jsonl";
  write_file(dangling, R"({"type":"session","version":3,"id":"x","timestamp":"t","cwd":"/"})"
                       "\n"
                       R"({"type":"message","id":"a","parentId":"ghost","timestamp":"t"})"
                       "\n");
  {
    auto session = pi::session::Session::load(dangling);
    check(session.size() == 1, "悬空 parentId: 保留 entry");
    check(session.active_branch().size() == 1, "悬空 parentId: 分支在孤儿处停止");
  }

  const auto duplicate = dir / "dup.jsonl";
  write_file(duplicate, R"({"type":"session","version":3,"id":"x","timestamp":"t","cwd":"/"})"
                        "\n"
                        R"({"type":"model_change","id":"a","parentId":null,"timestamp":"t"})"
                        "\n"
                        R"({"type":"model_change","id":"a","parentId":"a","timestamp":"t"})"
                        "\n");
  {
    auto session = pi::session::Session::load(duplicate);
    check(session.size() == 1, "重复 id: 跳过后续重复 entry");
  }

  const auto broken = dir / "broken.jsonl";
  write_file(broken, R"({"type":"session","version":3,"id":"x","timestamp":"t","cwd":"/"})"
                     "\n"
                     R"({"type":"model_change","id":"a","parentId":null,"timestamp":"t"})"
                     "\n"
                     R"({"type":"model_change",)"
                     "\n");
  {
    auto session = pi::session::Session::load(broken);
    check(session.size() == 1, "坏 JSON: 跳过坏行保留其余 entry");
  }

  const auto v1 = dir / "v1.jsonl";
  write_file(v1, R"({"type":"session","id":"v1-session","timestamp":"t","cwd":"/"})"
                  "\n"
                  R"({"type":"message","timestamp":"t","message":{"role":"user","content":[{"type":"text","text":"hi"}]}})"
                  "\n"
                  R"({"type":"message","timestamp":"t","message":{"role":"assistant","content":[{"type":"text","text":"yo"}]}})"
                  "\n");
  {
    auto session = pi::session::Session::load(v1);
    check(session.header().version == 3, "v1: header 迁移到 v3");
    check(session.size() == 2, "v1: entry 保留");
    if (session.size() == 2) {
      check(session.entries()[0].id() != session.entries()[1].id(), "v1: 生成不同 id");
      check(session.entries()[1].parent_id() == session.entries()[0].id(),
            "v1: parentId 串成链");
    }
    check(session.active_branch().size() == 2, "v1: 分支完整");
  }
  {
    std::ifstream in(v1);
    std::string first;
    std::getline(in, first);
    check(first.find("\"version\":3") != std::string::npos, "v1: 文件重写为 v3");
  }

  const auto v2 = dir / "v2.jsonl";
  write_file(v2, R"({"type":"session","version":2,"id":"v2-session","timestamp":"t","cwd":"/"})"
                  "\n"
                  R"({"type":"message","id":"a","parentId":null,"timestamp":"t","message":{"role":"hookMessage","content":[{"type":"text","text":"old"}]}})"
                  "\n");
  {
    auto session = pi::session::Session::load(v2);
    check(session.header().version == 3, "v2: header 迁移到 v3");
    if (session.size() == 1) {
      check(session.entries()[0].message().role() == "custom", "v2: hookMessage → custom");
    }
  }

  const auto empty = dir / "empty.jsonl";
  write_file(empty, "");
  check(throws_runtime_error([&] { (void)pi::session::Session::load(empty); }), "空文件报错");

  const auto no_parent = dir / "no-parent.jsonl";
  write_file(no_parent, R"({"type":"session","version":3,"id":"x","timestamp":"t","cwd":"/"})"
                        "\n"
                        R"({"type":"model_change","id":"a","timestamp":"t"})"
                        "\n");
  auto session = pi::session::Session::load(no_parent);
  check(session.find("a")->parent_id() == std::nullopt, "缺失 parentId 视为根");
}

// 用本机真实 pi 会话做兼容性回归；未设置环境变量时跳过。
void test_real_pi_sessions() {
  const char* env = std::getenv("PITH_PI_SESSION_DIR");
  if (env == nullptr || *env == '\0') {
    std::printf("SKIP: 未设置 PITH_PI_SESSION_DIR，跳过真实会话回归\n");
    return;
  }

  const std::filesystem::path root{env};
  if (!std::filesystem::exists(root)) {
    std::printf("SKIP: %s 不存在\n", env);
    return;
  }

  std::size_t files = 0;
  std::size_t entries = 0;
  for (const auto& item : std::filesystem::recursive_directory_iterator(root)) {
    if (!item.is_regular_file() || item.path().extension() != ".jsonl") {
      continue;
    }

    // 会话目录里还可能存放其他 JSONL（如工具观测包），按首行类型过滤。
    {
      std::ifstream probe(item.path(), std::ios::binary);
      std::string first;
      if (!std::getline(probe, first)) {
        continue;
      }
      const auto head = pi::session::Json::parse(first, nullptr, false);
      if (head.is_discarded() || !head.is_object() || head.value("type", "") != "session") {
        continue;
      }
    }

    try {
      auto session = pi::session::Session::load(item.path());
      ++files;
      entries += session.size();
      if (session.size() > 0) {
        check(!session.active_branch().empty(), "真实会话活跃分支非空");
        check(!session.active_leaf()->empty(), "真实会话 leaf 有效");
      }

      // 无损 round-trip：除首行 header 外，逐行与磁盘内容比对。
      std::ifstream raw_in(item.path(), std::ios::binary);
      std::string line;
      std::size_t idx = 0;
      bool header_line = true;
      bool mismatch = false;
      while (std::getline(raw_in, line)) {
        if (line.empty()) {
          continue;
        }
        if (header_line) {
          header_line = false;
          continue;
        }
        if (idx >= session.entries().size() || session.entries()[idx].raw_text() != line) {
          mismatch = true;
          break;
        }
        ++idx;
      }
      if (mismatch || idx != session.entries().size()) {
        std::fprintf(stderr, "FAIL: round-trip 不一致 %s (第 %zu 条)\n", item.path().c_str(),
                     idx + 1);
        ++g_failures;
      }
    } catch (const std::exception& e) {
      std::fprintf(stderr, "FAIL: 真实会话解析失败 %s: %s\n", item.path().c_str(), e.what());
      ++g_failures;
    }
  }
  std::printf("真实 pi 会话: %zu 个文件, %zu 条 entry\n", files, entries);
  check(files > 0, "至少解析一个真实会话");
}

void test_invalid_utf8_append(const std::filesystem::path& root) {
  const auto path = root / "utf8.jsonl";
  auto session = pi::session::Session::create(path, "/tmp/work", "utf8-session");
  std::string bad = "prefix\xff\xfe" "suffix";
  pi::session::Json message = pi::session::Json::object();
  message["role"] = "toolResult";
  message["content"] =
      pi::session::Json::array({pi::session::Json{{"type", "text"}, {"text", bad}}});
  const auto id = session.append_message(std::move(message));
  check(!id.empty(), "utf8: 含非法 UTF-8 的消息可追加");

  // 落盘结果必须是合法 JSON：非法字节被替换成 U+FFFD，否则后续 load
  // 或 provider 请求都会 dump 失败。
  std::ifstream in(path, std::ios::binary);
  std::string line;
  std::size_t lines = 0;
  bool all_valid = true;
  while (std::getline(in, line)) {
    ++lines;
    if (!line.empty() && !pi::session::Json::accept(line)) {
      all_valid = false;
    }
  }
  check(lines > 0, "utf8: 会话文件非空");
  check(all_valid, "utf8: 非法字节被替换后每行仍是合法 JSON");

  auto reloaded = pi::session::Session::load(path);
  check(reloaded.entries().size() == 1, "utf8: 重新加载成功");
}

} // namespace

int main() {
  TempDir dir;
  test_load_and_tree(dir.path);
  test_round_trip(dir.path);
  test_append_and_reload(dir.path);
  test_session_name(dir.path);
  test_branch(dir.path);
  test_leaf_and_branch_summary(dir.path);
  test_switch_and_branched(dir.path);
  test_compaction(dir.path);
  test_compaction_fallback(dir.path);
  test_entry_id_uniqueness(dir.path);
  test_truncated_tail(dir.path);
  test_usage_snapshot(dir.path);
  test_snapshot(dir.path);
  test_invalid_utf8_append(dir.path);
  test_errors(dir.path);
  test_real_pi_sessions();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("session: all checks passed");
  return 0;
}
