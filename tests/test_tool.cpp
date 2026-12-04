#include "agent/loop.hpp"
#include "platform/process.hpp"
#include "base/fs.hpp"
#include "tool_api/tool.hpp"
#include "provider/openai.hpp"
#include "session/store.hpp"
#include "tool/bash.hpp"
#include "tool/builtin.hpp"
#include "tool/diff.hpp"
#include "tool/edit.hpp"
#include "tool/find.hpp"
#include "tool/fs.hpp"
#include "tool/glob.hpp"
#include "tool/grep.hpp"
#include "tool/ls.hpp"
#include "tool/read.hpp"
#include "tool_api/sandbox.hpp"
#include "tool/tool_search.hpp"
#include "tool/write.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

using pi::agent::Json;
using pi::agent::ToolContext;
using pi::agent::ToolRegistry;
using pi::agent::ToolResult;

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pi-tool-test-" + pi::session::generate_entry_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void write_file(const std::filesystem::path& path, std::string_view content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

ToolContext context_for(const std::filesystem::path& dir) {
  ToolContext context;
  context.cwd = dir;
  return context;
}

void test_registry() {
  ToolRegistry registry;
  pi::tool::register_builtin_tools(registry);
  check(registry.size() == 7, "registry: 七个内置工具");
  check(registry.find("read") != nullptr, "registry: read");
  check(registry.find("write") != nullptr, "registry: write");
  check(registry.find("edit") != nullptr, "registry: edit");
  check(registry.find("bash") != nullptr, "registry: bash");
  check(registry.find("grep") != nullptr, "registry: grep");
  check(registry.find("find") != nullptr, "registry: find");
  check(registry.find("ls") != nullptr, "registry: ls");
  check(registry.find("nope") == nullptr, "registry: 未知工具返回空");
  check(registry.specs().size() == 7, "registry: specs 数量");

  using pi::agent::ToolExecutionMode;
  check(registry.find("read")->execution_mode() == ToolExecutionMode::Parallel,
        "registry: read 并行");
  check(registry.find("grep")->execution_mode() == ToolExecutionMode::Parallel,
        "registry: grep 并行");
  check(registry.find("find")->execution_mode() == ToolExecutionMode::Parallel,
        "registry: find 并行");
  check(registry.find("ls")->execution_mode() == ToolExecutionMode::Parallel, "registry: ls 并行");
  check(registry.find("bash")->execution_mode() == ToolExecutionMode::Sequential,
        "registry: bash 串行");
  check(registry.find("edit")->execution_mode() == ToolExecutionMode::Sequential,
        "registry: edit 串行");
  check(registry.find("write")->execution_mode() == ToolExecutionMode::Sequential,
        "registry: write 串行");

  registry.retain(
      [](const pi::agent::Tool& tool) { return tool.name() == "read" || tool.name() == "bash"; });
  check(registry.size() == 2, "registry: retain 后数量");
  check(registry.find("read") != nullptr && registry.find("bash") != nullptr,
        "registry: retain 保留指定工具");
  check(registry.find("edit") == nullptr, "registry: retain 移除其余工具");
  check(registry.specs().size() == 2, "registry: retain 后 specs");
}

class SearchMockTool final : public pi::agent::Tool {
public:
  SearchMockTool(std::string name, std::string description,
                 pi::agent::ToolExposure exposure = pi::agent::ToolExposure::Deferred,
                 std::string ns = "mcp__demo")
      : name_(std::move(name)), description_(std::move(description)), exposure_(exposure),
        namespace_(std::move(ns)) {}

  [[nodiscard]] std::string_view name() const noexcept override { return name_; }
  [[nodiscard]] std::string_view description() const noexcept override { return description_; }
  [[nodiscard]] pi::agent::ToolExposure exposure() const noexcept override { return exposure_; }
  [[nodiscard]] std::string_view namespace_name() const noexcept override { return namespace_; }
  [[nodiscard]] Json parameters() const override {
    return Json::parse(
        R"({"type":"object","properties":{"title":{"type":"string","description":"issue title"}}})");
  }
  ToolResult execute(const Json&, const ToolContext&) override {
    return ToolResult{"ok", false, Json::object()};
  }

private:
  std::string name_;
  std::string description_;
  pi::agent::ToolExposure exposure_;
  std::string namespace_;
};

void test_tool_exposure_and_search() {
  ToolRegistry registry;
  registry.add(std::make_shared<SearchMockTool>("read", "Read a file",
                                                pi::agent::ToolExposure::Direct, ""));
  auto create = std::make_shared<SearchMockTool>("mcp__demo__create_issue",
                                                 "Create an issue in the tracker");
  registry.add(create);
  registry.add(std::make_shared<SearchMockTool>("mcp__demo__search_issues",
                                                "按文本搜索问题（issues）"));

  check(registry.specs().size() == 1, "exposure: 只有 direct 工具进入请求");
  check(registry.deferred_tools().size() == 2, "exposure: deferred 数量");
  check(registry.has_deferred(), "exposure: has_deferred");
  check(!registry.is_active("mcp__demo__create_issue"), "exposure: 默认未激活");

  auto search = pi::tool::make_tool_search(registry);
  check(search->available(), "tool_search: 有 deferred 时可见");

  ToolContext ctx;
  ctx.registry = &registry;
  auto result = search->execute(Json::parse(R"({"query":"create issue","limit":1})"), ctx);
  check(!result.is_error, "tool_search: 成功");
  check(result.text.find("mcp__demo__create_issue") != std::string::npos,
        "tool_search: 命中 create_issue");
  check(result.text.find("search_issues") == std::string::npos, "tool_search: limit 生效");
  check(registry.is_active("mcp__demo__create_issue"), "tool_search: 已激活");
  check(registry.specs().size() == 2, "tool_search: 下一轮请求包含新工具");

  result = search->execute(Json::parse(R"({"query":"搜索 问题"})"), ctx);
  check(result.text.find("mcp__demo__search_issues") != std::string::npos,
        "tool_search: 中文/描述匹配");

  registry.activate("mcp__demo__search_issues");
  check(!search->available(), "tool_search: 全部加载后隐藏");

  registry.retain([](const pi::agent::Tool& tool) {
    return tool.name() == "read" || tool.name() == "mcp__demo__create_issue";
  });
  check(registry.is_active("mcp__demo__create_issue"), "exposure: retain 保留显式激活");
  check(registry.specs().size() == 2, "exposure: retain 后 specs");
}

void test_read() {
  TempDir dir;
  write_file(dir.path / "a.txt", "line1\nline2\nline3\nline4\n");
  pi::tool::ReadTool read;
  const auto ctx = context_for(dir.path);

  auto result = read.execute(Json::parse(R"({"path":"a.txt"})"), ctx);
  check(!result.is_error, "read: 成功");
  check(result.text == "line1\nline2\nline3\nline4", "read: 全文");

  result = read.execute(Json::parse(R"({"path":"a.txt","offset":2,"limit":2})"), ctx);
  check(result.text == "line2\nline3\n\n[1 more lines in file. Use offset=4 to continue.]",
        "read: offset/limit 与续读提示");

  result = read.execute(Json::parse(R"({"path":"a.txt","offset":10})"), ctx);
  check(result.is_error, "read: offset 越界报错");

  result = read.execute(Json::parse(R"({"path":"missing.txt"})"), ctx);
  check(result.is_error, "read: 文件不存在报错");

  result = read.execute(Json::parse(R"({"path":"."})"), ctx);
  check(result.is_error, "read: 目录报错");

#if !defined(_WIN32)
  if (std::filesystem::exists("/dev/null")) {
    result = read.execute(Json::parse(R"({"path":"/dev/null"})"), ctx);
    check(result.is_error, "read: 拒绝非普通文件");
  }
#endif

  write_file(dir.path / "bin.dat", std::string_view{"abc\0def", 7});
  result = read.execute(Json::parse(R"({"path":"bin.dat"})"), ctx);
  check(result.is_error, "read: 二进制报错");

  write_file(dir.path / "empty.txt", "");
  result = read.execute(Json::parse(R"({"path":"empty.txt"})"), ctx);
  check(!result.is_error && result.text.empty(), "read: 空文件");

  // 相对路径与 ~ 展开
  result = read.execute(Json::parse(R"({"path":"sub/../a.txt"})"), ctx);
  check(!result.is_error && result.text.starts_with("line1"), "read: 路径归一化");
}

void test_write() {
  TempDir dir;
  pi::tool::WriteTool write;
  const auto ctx = context_for(dir.path);

  auto result =
      write.execute(Json::parse(R"({"path":"sub/dir/b.txt","content":"hello\nworld\n"})"), ctx);
  check(!result.is_error, "write: 成功");
  check(result.text.find("Successfully wrote to") != std::string::npos, "write: 输出格式");
  check(read_file(dir.path / "sub/dir/b.txt") == "hello\nworld\n", "write: 内容与建目录");

  result = write.execute(Json::parse(R"({"path":"sub/dir/b.txt","content":"覆盖"})"), ctx);
  check(!result.is_error, "write: 覆盖成功");
  check(read_file(dir.path / "sub/dir/b.txt") == "覆盖", "write: 覆盖内容");

  result = write.execute(Json::parse(R"({"path":"x.txt"})"), ctx);
  check(result.is_error, "write: 缺少 content 报错");
}

void test_edit() {
  TempDir dir;
  pi::tool::EditTool edit;
  const auto ctx = context_for(dir.path);

  write_file(dir.path / "c.txt", "alpha beta gamma\n");
  auto result = edit.execute(
      Json::parse(R"({"path":"c.txt","edits":[{"oldText":"beta","newText":"BETA"}]})"), ctx);
  check(!result.is_error, "edit: 单块成功");
  check(result.text.find("replaced 1 block") != std::string::npos, "edit: 输出格式");
  check(read_file(dir.path / "c.txt") == "alpha BETA gamma\n", "edit: 内容");

  result = edit.execute(Json::parse(R"({"path":"c.txt","edits":[
      {"oldText":"BETA","newText":"BETA2"},
      {"oldText":"gamma","newText":"GAMMA"}]})"),
                        ctx);
  check(result.text.find("replaced 2 block") != std::string::npos, "edit: 多块替换");
  check(read_file(dir.path / "c.txt") == "alpha BETA2 GAMMA\n", "edit: 多块内容");

  result = edit.execute(
      Json::parse(R"({"path":"c.txt","edits":[{"oldText":"nope","newText":"x"}]})"), ctx);
  check(result.is_error, "edit: 找不到报错");
  check(result.text.find("Could not find the exact text") != std::string::npos, "edit: 找不到文案");

  write_file(dir.path / "dup.txt", "dup dup\n");
  result = edit.execute(
      Json::parse(R"({"path":"dup.txt","edits":[{"oldText":"dup","newText":"x"}]})"), ctx);
  check(result.is_error, "edit: 多处匹配报错");
  check(result.text.find("occurrences of the text") != std::string::npos, "edit: 多处文案");

  result =
      edit.execute(Json::parse(R"({"path":"c.txt","edits":[{"oldText":"","newText":"x"}]})"), ctx);
  check(result.is_error, "edit: 空 oldText 报错");

  result = edit.execute(Json::parse(R"({"path":"c.txt","edits":[]})"), ctx);
  check(result.is_error, "edit: 空 edits 报错");
}

void test_edit_fuzzy_and_diff() {
  TempDir dir;
  pi::tool::EditTool edit;
  const auto ctx = context_for(dir.path);

  write_file(dir.path / "space.txt", "foo   \nbar\n");
  auto result = edit.execute(
      Json::parse(R"({"path":"space.txt","edits":[{"oldText":"foo\n","newText":"FOO\n"}]})"), ctx);
  check(!result.is_error, "edit fuzzy: 行尾空白");
  check(read_file(dir.path / "space.txt") == "FOO\nbar\n", "edit fuzzy: 行尾空白结果");
  check(result.details.contains("diff"), "edit fuzzy: 返回 diff");
  if (result.details.contains("diff")) {
    const std::string diff = result.details["diff"].get<std::string>();
    check(diff.find("-foo") != std::string::npos, "edit diff: 删除行");
    check(diff.find("+FOO") != std::string::npos, "edit diff: 新增行");
    check(result.details.value("firstChangedLine", 0u) == 1u, "edit diff: firstChangedLine");
  }

  write_file(dir.path / "smart.txt", "say \xE2\x80\x9Chi\xE2\x80\x9D\n");
  result = edit.execute(
      Json::parse(
          R"({"path":"smart.txt","edits":[{"oldText":"say \"hi\"\n","newText":"say \"bye\"\n"}]})"),
      ctx);
  check(!result.is_error, "edit fuzzy: 智能引号");
  check(read_file(dir.path / "smart.txt") == "say \"bye\"\n", "edit fuzzy: 智能引号结果");

  write_file(dir.path / "wide.txt", "\xEF\xBC\xA1\xEF\xBC\xA2\xEF\xBC\xA3\n");
  result = edit.execute(
      Json::parse(R"({"path":"wide.txt","edits":[{"oldText":"ABC\n","newText":"XYZ\n"}]})"), ctx);
  check(!result.is_error, "edit fuzzy: 全角字符");
  check(read_file(dir.path / "wide.txt") == "XYZ\n", "edit fuzzy: 全角结果");

  write_file(dir.path / "fuzzy-crlf.txt", "a  \r\nb\r\n");
  result = edit.execute(
      Json::parse(R"({"path":"fuzzy-crlf.txt","edits":[{"oldText":"a\nb\n","newText":"x\ny\n"}]})"),
      ctx);
  check(!result.is_error, "edit fuzzy: CRLF");
  check(read_file(dir.path / "fuzzy-crlf.txt") == "x\r\ny\r\n", "edit fuzzy: 保留 CRLF");

  write_file(dir.path / "multi.txt", "keep\nold one\nold two\nkeep2\n");
  result = edit.execute(Json::parse(R"({"path":"multi.txt","edits":[
      {"oldText":"old one\nold two\n","newText":"new one\nnew two\n"}]})"),
                        ctx);
  check(!result.is_error, "edit fuzzy: 多行块");
  check(read_file(dir.path / "multi.txt") == "keep\nnew one\nnew two\nkeep2\n",
        "edit fuzzy: 多行块结果");
}

void test_sandbox_policy() {
  TempDir dir;
  const auto root = dir.path / "ws";
  std::filesystem::create_directories(root);
  const auto outside = dir.path / "outside.txt";
  pi::tool::SandboxConfig sandbox;
  sandbox.workspace_only = true;
  sandbox.root = std::filesystem::canonical(root);

  auto ctx = context_for(root);
  ctx.sandbox = sandbox;

  pi::tool::WriteTool write;
  auto result = write.execute(Json{{"path", "inside.txt"}, {"content", "ok\n"}}, ctx);
  check(!result.is_error, "sandbox: 工作区内写入允许");
  result = write.execute(Json{{"path", "nested/deep/file.txt"}, {"content", "nested\n"}}, ctx);
  check(!result.is_error && read_file(root / "nested" / "deep" / "file.txt") == "nested\n",
        "sandbox: 沙箱内嵌套目录写入");
  result = write.execute(Json{{"path", pi::fs::to_utf8(outside)}, {"content", "bad\n"}}, ctx);
  check(result.is_error && result.text.find("不在工作区沙箱内") != std::string::npos,
        "sandbox: 工作区外写入拒绝");
  check(!std::filesystem::exists(outside), "sandbox: 外部文件未创建");

  result = write.execute(Json{{"path", "../escape.txt"}, {"content", "bad\n"}}, ctx);
  check(result.is_error, "sandbox: .. 逃逸拒绝");

  const auto link = root / "link";
  std::error_code ec;
  std::filesystem::create_directory_symlink(dir.path, link, ec);
  if (!ec) {
    result = write.execute(Json{{"path", "link/symlink-escape.txt"}, {"content", "bad\n"}}, ctx);
    check(result.is_error, "sandbox: symlink 逃逸拒绝");
    check(!std::filesystem::exists(dir.path / "symlink-escape.txt"), "sandbox: symlink 未写出");
  }

  pi::tool::EditTool edit;
  write_file(root / "edit.txt", "old\n");
  result =
      edit.execute(Json{{"path", "edit.txt"},
                        {"edits", Json::array({Json{{"oldText", "old"}, {"newText", "new"}}})}},
                   ctx);
  check(!result.is_error && read_file(root / "edit.txt") == "new\n", "sandbox: 编辑工作区内文件");

  pi::tool::ReadTool read;
  const auto read_outside = read.execute(Json{{"path", pi::fs::to_utf8(outside)}}, ctx);
  check(read_outside.is_error, "sandbox: 外部文件不存在");

  check(pi::tool::sandbox_backend_name(sandbox) != "none", "sandbox: backend 名称");
  const auto temp_result = pi::tool::ensure_sandbox_temp_dir(sandbox);
  check(temp_result && *temp_result == std::filesystem::canonical(root) / ".pith-tmp",
        "sandbox: 临时目录在工作区内");
}

#if defined(__APPLE__)
// 受限环境（例如外层 DSH 沙箱）会拒绝嵌套 sandbox-exec；此时后端名称仍是
// sandbox-exec，但任何命令都无法启动。先做一次最小能力探测，失败则 SKIP，
// 避免把环境限制误报成代码回归。
bool sandbox_exec_can_apply() {
  return std::system("/usr/bin/sandbox-exec -p '(version 1)(allow default)' /bin/true "
                     ">/dev/null 2>&1") == 0;
}
#endif

void test_bash_sandbox() {
#if defined(__APPLE__) || defined(_WIN32)
  TempDir dir;
  const auto root = dir.path / "ws";
  std::filesystem::create_directories(root);
  const auto outside = dir.path / "bash-outside.txt";
  pi::tool::SandboxConfig sandbox;
  sandbox.workspace_only = true;
  sandbox.root = std::filesystem::canonical(root);
  if (pi::tool::sandbox_backend_name(sandbox) == "unavailable") {
    return;
  }

  bool sandbox_usable = true;
#if defined(__APPLE__)
  sandbox_usable = sandbox_exec_can_apply();
  if (!sandbox_usable) {
    std::fputs("SKIP: 当前环境禁止嵌套 sandbox-exec，跳过 bash 沙箱断言\n", stderr);
  }
#endif

  if (sandbox_usable) {
    auto ctx = context_for(root);
    ctx.sandbox = sandbox;
    pi::tool::BashTool bash;
#if defined(_WIN32)
    const std::string command =
        "echo inside>inside.txt & echo outside>" + pi::fs::to_utf8(outside) +
        " & set TMPDIR & exit /b 1";
    const auto result = bash.execute(Json{{"command", command}}, ctx);
    check(result.is_error && !std::filesystem::exists(outside), "bash sandbox: 外部写入被拒绝");
    check(read_file(root / "inside.txt").find("inside") != std::string::npos,
          "bash sandbox: 工作区内写入成功");
    check(result.text.find("TMPDIR=" + pi::fs::to_utf8(std::filesystem::canonical(root / ".pith-tmp"))) !=
              std::string::npos,
          "bash sandbox: TMPDIR 指向工作区");
#else
    const std::string command = "echo inside > inside.txt; echo outside > " + pi::fs::to_utf8(outside) +
                                "; printf 'TMP=%s' \"$TMPDIR\"";
    const auto result = bash.execute(Json{{"command", command}}, ctx);
    check(result.text.find("Operation not permitted") != std::string::npos,
          "bash sandbox: 外部写入被拒绝");
    check(read_file(root / "inside.txt") == "inside\n", "bash sandbox: 工作区内写入成功");
    check(!std::filesystem::exists(outside), "bash sandbox: 外部文件未创建");
    check(result.text.find("TMP=" + pi::fs::to_utf8(std::filesystem::canonical(root / ".pith-tmp"))) !=
              std::string::npos,
          "bash sandbox: TMPDIR 指向工作区");
#endif
  }

  // off 模式不受影响。
  pi::tool::BashTool plain;
  auto plain_ctx = context_for(root);
  plain_ctx.sandbox = pi::tool::SandboxConfig{};
  const auto free = plain.execute(Json{{"command", "echo free > " + pi::fs::to_utf8(outside)}}, plain_ctx);
  check(!free.is_error && std::filesystem::exists(outside), "bash sandbox: off 模式不限制");
#else
  (void)0;
#endif
}

void test_diff() {
  const auto simple = pi::tool::unified_diff("a\nb\nc\n", "a\nB\nc\n", "f.txt");
  check(!simple.unified.empty(), "diff: 非空");
  check(simple.unified.find("--- f.txt") != std::string::npos, "diff: header");
  check(simple.unified.find("@@") != std::string::npos, "diff: hunk");
  check(simple.unified.find("-b") != std::string::npos &&
            simple.unified.find("+B") != std::string::npos,
        "diff: 行");
  check(simple.first_changed_line == 2, "diff: firstChangedLine");

  const auto same = pi::tool::unified_diff("a\n", "a\n", "f.txt");
  check(same.unified.empty(), "diff: 无变化");

  const auto added = pi::tool::unified_diff("", "a\nb\n", "f.txt");
  check(added.unified.find("+a") != std::string::npos, "diff: 空文件新增");

  const auto removed = pi::tool::unified_diff("a\nb\n", "", "f.txt");
  check(removed.unified.find("-a") != std::string::npos, "diff: 删除全部");
}

void test_bash_streaming() {
  TempDir dir;
  pi::tool::BashTool bash;
  const auto ctx = context_for(dir.path);

  std::string streamed;
  std::size_t chunks = 0;
  const auto result = bash.execute_with_updates(
      Json::parse(R"({"command":"printf 'stream-a\\n'; sleep 0.05; printf 'stream-b\\n'"})"), ctx,
      [&](std::string_view chunk) {
        ++chunks;
        streamed.append(chunk);
      });
  check(!result.is_error, "bash stream: 成功");
  check(chunks >= 1, "bash stream: 有增量");
  check(streamed.find("stream-a") != std::string::npos &&
            streamed.find("stream-b") != std::string::npos,
        "bash stream: 增量内容");
  check(result.text.find("stream-a") != std::string::npos &&
            result.text.find("stream-b") != std::string::npos,
        "bash stream: 最终结果仍完整");
}

void test_bash() {
  TempDir dir;
  pi::tool::BashTool bash;
  const auto ctx = context_for(dir.path);

  auto result = bash.execute(Json::parse(R"({"command":"echo hi"})"), ctx);
  check(!result.is_error && result.text == "hi\n", "bash: echo");

  result = bash.execute(Json::parse(R"({"command":"echo err >&2; exit 3"})"), ctx);
  check(result.is_error, "bash: 非零退出标记错误");
  check(result.text.find("err") != std::string::npos, "bash: stderr 合并");
  check(result.text.find("Command exited with code 3") != std::string::npos, "bash: 退出码文案");
  check(result.details.value("exitCode", -1) == 3, "bash: 结构化退出码");

  result = bash.execute(Json::parse(R"({"command":"true"})"), ctx);
  check(!result.is_error && result.text == "(no output)", "bash: 空输出");

  result = bash.execute(Json::parse(R"({"command":"pwd"})"), ctx);
  check(result.text == pi::fs::to_utf8(std::filesystem::canonical(dir.path)) + "\n", "bash: cwd");

  result = bash.execute(Json::parse(R"({"command":"echo out; echo err >&2"})"), ctx);
  check(result.text.find("out") != std::string::npos &&
            result.text.find("err") != std::string::npos,
        "bash: stdout+stderr");

  const auto start = std::chrono::steady_clock::now();
  result = bash.execute(Json::parse(R"({"command":"sleep 10","timeout":1})"), ctx);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();
  check(result.is_error, "bash: 超时报错");
  check(result.text.find("timed out") != std::string::npos, "bash: 超时文案");
  check(elapsed < 5000, "bash: 超时及时返回");

  result = bash.execute(Json::parse(R"({"command":"yes x | head -c 100000"})"), ctx);
  check(!result.is_error, "bash: 大输出成功");
  check(result.text.find("Full output:") != std::string::npos, "bash: 大输出截断");
  check(result.text.size() < 100000, "bash: 截断后体积受限");
  check(!result.text.empty(), "bash: 大输出非空");
  check(result.details.contains("fullOutputPath"), "bash: 完整输出路径");
  check(result.details["truncation"].value("truncated", false), "bash: 截断 details");

  result = bash.execute(Json::parse(R"({"command":"seq 1 3000"})"), ctx);
  check(!result.is_error, "bash: 多行成功");
  check(result.text.starts_with("1001\n"), "bash: 保留尾部 2000 行");
  check(result.text.find("of 3000") != std::string::npos, "bash: 行数提示");
}

void test_bash_full_output_error() {
#if !defined(_WIN32)
  if (::geteuid() == 0) {
    return; // root 不受目录权限限制
  }
  TempDir dir;
  pi::tool::BashTool bash;
  const auto ctx = context_for(dir.path);
  const auto blocked = dir.path / "no-write";
  std::filesystem::create_directories(blocked);
  std::filesystem::permissions(
      blocked, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec,
      std::filesystem::perm_options::replace);

  const char* saved_tmp = std::getenv("TMPDIR");
  const std::string saved_tmp_text = saved_tmp != nullptr ? saved_tmp : "";
  pi::platform::set_env("TMPDIR", blocked.c_str());
  const auto result = bash.execute(Json::parse(R"({"command":"seq 1 3000"})"), ctx);
  if (saved_tmp != nullptr) {
    pi::platform::set_env("TMPDIR", saved_tmp_text.c_str());
  } else {
    pi::platform::unset_env("TMPDIR");
  }
  std::filesystem::permissions(blocked, std::filesystem::perms::owner_all,
                               std::filesystem::perm_options::replace);

  check(result.text.find("Full output could not be saved") != std::string::npos,
        "bash: 完整输出失败原因进入上下文");
  check(result.details.contains("fullOutputError"), "bash: fullOutputError details");
  check(result.details.contains("fullOutputPath") == false, "bash: 失败时无 fullOutputPath");
#endif
}

void test_glob() {
  using pi::tool::glob_match;
  check(glob_match("*.ts", "a.ts"), "glob: 单层星号");
  check(!glob_match("*.ts", "a/b.ts"), "glob: 星号不跨越分隔符");
  check(glob_match("**/*.ts", "a.ts"), "glob: ** 允许零层目录");
  check(glob_match("**/*.ts", "a/b.ts"), "glob: ** 跨层");
  check(glob_match("src/**/*.spec.ts", "src/a/b.spec.ts"), "glob: 中间 **");
  check(!glob_match("src/**/*.spec.ts", "lib/a.spec.ts"), "glob: 前缀锚定");
  check(glob_match("{a,b}.txt", "b.txt"), "glob: 花括号候选");
  check(glob_match("file?.[ch]", "file1.c"), "glob: ? 与字符类");
  check(!glob_match("file?.[ch]", "file12.c"), "glob: ? 只匹配一个字符");
  check(glob_match("[!a]*", "bc"), "glob: 字符类取反");
  check(!glob_match("[!a]*", "ab"), "glob: 字符类取反不匹配");
  check(glob_match("a\\*b", "a*b"), "glob: 转义星号");
}

void test_find() {
  TempDir dir;
  pi::tool::FindTool find;
  const auto ctx = context_for(dir.path);

  write_file(dir.path / "src/main.cpp", "int main() {}\n");
  write_file(dir.path / "src/nested/deep.cpp", "");
  write_file(dir.path / "src/util.hpp", "");
  write_file(dir.path / "tests/a_test.cpp", "");
  write_file(dir.path / ".hidden/file.cpp", "");
  write_file(dir.path / "docs/readme.md", "");
  write_file(dir.path / "build/out.cpp", "");
  write_file(dir.path / "debug.log", "");
  write_file(dir.path / "keep.log", "");
  write_file(dir.path / ".gitignore", "build/\n*.log\n!keep.log\n");

  auto result = find.execute(Json::parse(R"({"pattern":"*.cpp"})"), ctx);
  check(!result.is_error, "find: 成功");
  const std::string expected =
      ".hidden/file.cpp\nsrc/main.cpp\nsrc/nested/deep.cpp\ntests/a_test.cpp";
  check(result.text == expected, "find: 文件名匹配与 gitignore");
  check(result.text.find("build/out.cpp") == std::string::npos, "find: 忽略目录");

  result = find.execute(Json::parse(R"({"pattern":"src/**/*.cpp"})"), ctx);
  check(!result.is_error, "find: 路径模式成功");
  check(result.text == "src/main.cpp\nsrc/nested/deep.cpp", "find: 路径模式结果");

  result = find.execute(Json::parse(R"({"pattern":"*.cpp","limit":1})"), ctx);
  check(!result.is_error, "find: limit 成功");
  check(result.text.find(".hidden/file.cpp") == 0, "find: limit 保留首条");
  check(result.text.find("1 results limit reached. Use limit=2") != std::string::npos,
        "find: limit 提示");

  result = find.execute(Json::parse(R"({"pattern":"*.rs"})"), ctx);
  check(!result.is_error && result.text == "No files found matching pattern", "find: 无结果");

  result = find.execute(Json::parse(R"({"pattern":"*.cpp","path":"missing"})"), ctx);
  check(result.is_error && result.text.find("Path not found") != std::string::npos,
        "find: 路径不存在");

  result = find.execute(Json::parse(R"({"pattern":"*.cpp","path":"src/main.cpp"})"), ctx);
  check(result.is_error && result.text.find("Not a directory") != std::string::npos,
        "find: 非目录报错");
}

void test_find_ancestor_gitignore() {
  TempDir repo;
  pi::tool::FindTool find;

  // repo 是 git 仓库根；从子目录搜索时应继承根 .gitignore。
  write_file(repo.path / ".git/HEAD", "ref: refs/heads/main\n");
  write_file(repo.path / ".gitignore", "*.log\n/src/generated/\n!keep.log\n");
  write_file(repo.path / "src/main.cpp", "");
  write_file(repo.path / "src/debug.log", "");
  write_file(repo.path / "src/keep.log", "");
  write_file(repo.path / "src/generated/gen.cpp", "");
  write_file(repo.path / "src/nested/other.log", "");
  write_file(repo.path / "src/nested/nested.txt", "");

  // 嵌套仓库：父仓库 .gitignore 不应进入 lib。
  write_file(repo.path / "lib/.git/HEAD", "ref: refs/heads/main\n");
  write_file(repo.path / "lib/.gitignore", "*.tmp\n");
  write_file(repo.path / "lib/app.log", "");
  write_file(repo.path / "lib/cache.tmp", "");

  ToolContext src_ctx = context_for(repo.path);
  auto result = find.execute(Json::parse(R"({"pattern":"*.cpp","path":"src"})"), src_ctx);
  check(!result.is_error && result.text == "main.cpp",
        "find ancestor: 锚定祖先规则屏蔽目录");

  result = find.execute(Json::parse(R"({"pattern":"*.log","path":"src"})"), src_ctx);
  check(!result.is_error && result.text == "keep.log",
        "find ancestor: 继承 *.log 与 !keep.log");

  result = find.execute(Json::parse(R"({"pattern":"*.log","path":"src/nested"})"), src_ctx);
  check(!result.is_error && result.text == "No files found matching pattern",
        "find ancestor: 子目录继承未锚定规则");

  result = find.execute(Json::parse(R"({"pattern":"*.log","path":"lib"})"), src_ctx);
  check(!result.is_error && result.text == "app.log",
        "find ancestor: 嵌套仓库隔离父规则");

  result = find.execute(Json::parse(R"({"pattern":"*.tmp","path":"lib"})"), src_ctx);
  check(!result.is_error && result.text == "No files found matching pattern",
        "find ancestor: 嵌套仓库自身规则生效");

  result = find.execute(Json::parse(R"({"pattern":"*.log"})"), src_ctx);
  check(!result.is_error && result.text.find("lib/app.log") != std::string::npos &&
            result.text.find("src/keep.log") != std::string::npos &&
            result.text.find("src/debug.log") == std::string::npos &&
            result.text.find("src/nested/other.log") == std::string::npos,
        "find ancestor: 仓库根遍历与嵌套边界");
}

void test_ignore_files() {
  TempDir repo;
  pi::tool::FindTool find;

  write_file(repo.path / ".git/HEAD", "ref: refs/heads/main\n");
  write_file(repo.path / ".git/info/exclude", "excluded.txt\n");
  write_file(repo.path / ".gitignore", "*.log\n");
  write_file(repo.path / ".ignore", "!keep.log\n!fd.log\n*.tmp\n");
  write_file(repo.path / ".fdignore", "fd.log\n");
  write_file(repo.path / "src/debug.log", "");
  write_file(repo.path / "src/keep.log", "");
  write_file(repo.path / "src/fd.log", "");
  write_file(repo.path / "src/nested.log", "");
  write_file(repo.path / "src/excluded.txt", "");
  write_file(repo.path / "src/cache.tmp", "");
  write_file(repo.path / "src/normal.txt", "");

  write_file(repo.path / "lib/.git/HEAD", "ref: refs/heads/main\n");
  write_file(repo.path / "lib/.gitignore", "local.log\n");
  write_file(repo.path / "lib/app.log", "");
  write_file(repo.path / "lib/local.log", "");
  write_file(repo.path / "lib/cache.tmp", "");

  const ToolContext ctx = context_for(repo.path);

  auto result = find.execute(Json::parse(R"({"pattern":"*","path":"src"})"), ctx);
  check(!result.is_error && result.text == "keep.log\nnormal.txt",
        "ignore files: gitignore < ignore < fdignore 与 info/exclude");

  result = find.execute(Json::parse(R"({"pattern":"*.tmp","path":"src"})"), ctx);
  check(!result.is_error && result.text == "No files found matching pattern",
        "ignore files: 祖先 .ignore 继承");

  result = find.execute(Json::parse(R"({"pattern":"fd.log","path":"src"})"), ctx);
  check(!result.is_error && result.text == "No files found matching pattern",
        "ignore files: 祖先 .fdignore 继承");

  result = find.execute(Json::parse(R"({"pattern":"excluded.txt","path":"src"})"), ctx);
  check(!result.is_error && result.text == "No files found matching pattern",
        "ignore files: 祖先 .git/info/exclude 继承");

  result = find.execute(Json::parse(R"({"pattern":"*.log","path":"lib"})"), ctx);
  check(!result.is_error && result.text == "app.log",
        "ignore files: 外层 .gitignore 不进入嵌套仓库");

  result = find.execute(Json::parse(R"({"pattern":"*.tmp","path":"lib"})"), ctx);
  check(!result.is_error && result.text == "No files found matching pattern",
        "ignore files: 外层 .ignore 仍作用于嵌套仓库");

  result = find.execute(Json::parse(R"({"pattern":"*.log"})"), ctx);
  check(!result.is_error && result.text.find("src/keep.log") != std::string::npos &&
            result.text.find("lib/app.log") != std::string::npos &&
            result.text.find("src/debug.log") == std::string::npos &&
            result.text.find("src/fd.log") == std::string::npos &&
            result.text.find("src/nested.log") == std::string::npos &&
            result.text.find("lib/local.log") == std::string::npos,
        "ignore files: 仓库根遍历综合");
}

void test_ls() {
  TempDir dir;
  pi::tool::LsTool ls;
  const auto ctx = context_for(dir.path);

  write_file(dir.path / "b.txt", "");
  write_file(dir.path / "a.txt", "");
  write_file(dir.path / ".hidden", "");
  write_file(dir.path / "Dir/x", "");
  write_file(dir.path / "dir2/y", "");

  auto result = ls.execute(Json::parse(R"({})"), ctx);
  check(!result.is_error, "ls: 成功");
  check(result.text == ".hidden\na.txt\nb.txt\nDir/\ndir2/", "ls: 排序、目录后缀与点文件");

  result = ls.execute(Json::parse(R"({"limit":2})"), ctx);
  check(!result.is_error && result.text.starts_with(".hidden\na.txt"), "ls: limit 结果");
  check(result.text.find("2 entries limit reached. Use limit=4") != std::string::npos,
        "ls: limit 提示");

  write_file(dir.path / "empty/.keep", "");
  result = ls.execute(Json::parse(R"({"path":"empty"})"), ctx);
  check(!result.is_error && result.text == ".keep", "ls: 子目录");

  std::filesystem::create_directories(dir.path / "truly-empty");
  result = ls.execute(Json::parse(R"({"path":"truly-empty"})"), ctx);
  check(!result.is_error && result.text == "(empty directory)", "ls: 空目录");

  result = ls.execute(Json::parse(R"({"path":"missing"})"), ctx);
  check(result.is_error && result.text.find("Path not found") != std::string::npos,
        "ls: 路径不存在");

  result = ls.execute(Json::parse(R"({"path":"a.txt"})"), ctx);
  check(result.is_error && result.text.find("Not a directory") != std::string::npos,
        "ls: 非目录报错");
}

void test_grep() {
  TempDir dir;
  pi::tool::GrepTool grep;
  const auto ctx = context_for(dir.path);

  write_file(dir.path / "src/a.cpp", "int foo = 1;\nint bar = 2;\nFOO again\n");
  write_file(dir.path / "src/b.ts", "const foo = 3;\n");
  write_file(dir.path / "debug.log", "foo\n");
  write_file(dir.path / "keep.log", "foo kept\n");
  write_file(dir.path / "binary.bin", std::string_view{"foo\0bar", 7});
  write_file(dir.path / ".gitignore", "*.log\n!keep.log\n");

  auto result = grep.execute(Json::parse(R"({"pattern":"foo","literal":true})"), ctx);
  check(!result.is_error, "grep: 字面量成功");
  check(result.text ==
            "keep.log:1: foo kept\nsrc/a.cpp:1: int foo = 1;\nsrc/b.ts:1: const foo = 3;",
        "grep: 字面量结果与 gitignore/二进制过滤");

  result = grep.execute(Json::parse(R"({"pattern":"fo+","ignoreCase":true,"glob":"*.cpp"})"), ctx);
  check(!result.is_error, "grep: 正则/忽略大小写/glob");
  check(result.text == "src/a.cpp:1: int foo = 1;\nsrc/a.cpp:3: FOO again", "grep: 正则结果");

  result = grep.execute(Json::parse(R"({"pattern":"bar","path":"src/a.cpp"})"), ctx);
  check(!result.is_error && result.text == "a.cpp:2: int bar = 2;", "grep: 单文件搜索");

  write_file(dir.path / "ctx.txt", "before\nmatch\nafter\nfar\n");
  result = grep.execute(Json::parse(R"({"pattern":"match","context":1})"), ctx);
  check(result.text == "ctx.txt-1- before\nctx.txt:2: match\nctx.txt-3- after",
        "grep: 上下文行格式");

  write_file(dir.path / "f1.txt", "foo\nfoo\n");
  write_file(dir.path / "f2.txt", "foo\n");
  result =
      grep.execute(Json::parse(R"({"pattern":"foo","literal":true,"limit":1,"path":"."})"), ctx);
  check(result.text.find("1 matches limit reached. Use limit=2") != std::string::npos,
        "grep: limit 提示");
  check(result.text.find("f2.txt") == std::string::npos, "grep: 达到 limit 后停止");

  result = grep.execute(Json::parse(R"({"pattern":"nope"})"), ctx);
  check(!result.is_error && result.text == "No matches found", "grep: 无结果");

  result = grep.execute(Json::parse(R"({"pattern":"["})"), ctx);
  check(result.is_error && result.text.find("Invalid regex") != std::string::npos,
        "grep: 非法正则");

  result = grep.execute(Json::parse(R"({"pattern":"bar","path":"missing"})"), ctx);
  check(result.is_error && result.text.find("Path not found") != std::string::npos,
        "grep: 路径不存在");

  write_file(dir.path / "long.txt",
             std::string(600, 'a') + " needle " + std::string(100, 'b') + "\n");
  result = grep.execute(Json::parse(R"({"pattern":"needle","path":"long.txt"})"), ctx);
  check(!result.is_error, "grep: 长行成功");
  check(result.text.find("... [truncated]") != std::string::npos, "grep: 长行截断");
  check(result.text.find("Some lines truncated to 500 chars") != std::string::npos,
        "grep: 长行提示");
}

void test_edit_semantics() {
  TempDir dir;
  pi::tool::EditTool edit;
  const auto ctx = context_for(dir.path);

  // 两块 oldText 都针对原始文件匹配：第二块不应看到第一块的结果。
  write_file(dir.path / "orig.txt", "one two three\n");
  auto result = edit.execute(Json::parse(R"({"path":"orig.txt","edits":[
      {"oldText":"one","newText":"two"},
      {"oldText":"two","newText":"TWO"}]})"),
                             ctx);
  check(!result.is_error, "edit: 多块对原始文件匹配");
  check(read_file(dir.path / "orig.txt") == "two TWO three\n", "edit: 原始匹配结果");

  write_file(dir.path / "overlap.txt", "abcdef\n");
  result = edit.execute(Json::parse(R"({"path":"overlap.txt","edits":[
      {"oldText":"abcd","newText":"x"},
      {"oldText":"cdef","newText":"y"}]})"),
                        ctx);
  check(result.is_error && result.text.find("overlap") != std::string::npos, "edit: 重叠区间报错");

  write_file(dir.path / "crlf.txt", "a\r\nb\r\n");
  result = edit.execute(
      Json::parse(R"({"path":"crlf.txt","edits":[{"oldText":"a\nb","newText":"x\ny"}]})"), ctx);
  check(!result.is_error, "edit: CRLF 文件成功");
  check(read_file(dir.path / "crlf.txt") == "x\r\ny\r\n", "edit: 保留 CRLF");

  write_file(dir.path / "bom.txt", "\xEF\xBB\xBFhello\n");
  result = edit.execute(
      Json::parse(R"({"path":"bom.txt","edits":[{"oldText":"hello","newText":"world"}]})"), ctx);
  check(!result.is_error, "edit: BOM 文件成功");
  check(read_file(dir.path / "bom.txt") == "\xEF\xBB\xBFworld\n", "edit: 保留 BOM");

  write_file(dir.path / "same.txt", "abc\n");
  result = edit.execute(
      Json::parse(R"({"path":"same.txt","edits":[{"oldText":"abc","newText":"abc"}]})"), ctx);
  check(result.is_error && result.text.find("No changes made") != std::string::npos,
        "edit: 无变化报错");
}

void test_read_image() {
  TempDir dir;
  const auto ctx = context_for(dir.path);
  const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + "fake-image-bytes";
  write_file(dir.path / "pixel.png", png);
  pi::tool::ReadTool read;
  const auto result = read.execute(Json::parse(R"({"path":"pixel.png"})"), ctx);
  check(!result.is_error, "read image: 成功");
  check(result.text.find("[image: image/png") != std::string::npos, "read image: 预览");
  check(result.content.size() == 2, "read image: 内容块");
  if (result.content.size() == 2) {
    check(result.content[0].value("type", "") == "text", "read image: text 块");
    check(result.content[1].value("type", "") == "image", "read image: image 块");
    check(result.content[1].value("mimeType", "") == "image/png", "read image: mime");
    check(!result.content[1].value("data", std::string{}).empty(), "read image: base64");
  }
}

void test_read_limits() {
  TempDir dir;
  pi::tool::ReadTool read;
  const auto ctx = context_for(dir.path);

  write_file(dir.path / "long_line.txt", std::string(60000, 'a') + "\n");
  auto result = read.execute(Json::parse(R"({"path":"long_line.txt"})"), ctx);
  check(!result.is_error, "read: 超长单行不报错");
  check(result.text.find("exceeds 50.0KB limit") != std::string::npos, "read: 超长单行提示");
  check(result.text.find("Use bash: sed -n") != std::string::npos, "read: 超长单行 bash 兜底");

  std::string many;
  for (int i = 0; i < 3000; ++i) {
    many += "x\n";
  }
  write_file(dir.path / "many.txt", many);
  result = read.execute(Json::parse(R"({"path":"many.txt"})"), ctx);
  check(!result.is_error, "read: 多行成功");
  check(result.text.find("[Showing lines 1-2000 of 3000. Use offset=2001 to continue.]") !=
            std::string::npos,
        "read: 2000 行截断");

  std::string wide;
  for (int i = 0; i < 1000; ++i) {
    wide += std::string(99, 'y') + "\n";
  }
  write_file(dir.path / "wide.txt", wide);
  result = read.execute(Json::parse(R"({"path":"wide.txt"})"), ctx);
  check(!result.is_error, "read: 宽文件成功");
  check(result.text.find("(50.0KB limit)") != std::string::npos, "read: 字节上限提示");

  result = read.execute(Json::parse(R"({"path":"many.txt","offset":9999})"), ctx);
  check(result.is_error && result.text.find("beyond end of file") != std::string::npos,
        "read: offset 越界文案");
}

void test_truncate() {
  using pi::tool::truncate_head;
  using pi::tool::truncate_tail;

  auto head = truncate_head("a\nb\nc", 2, 100);
  check(head.truncated && head.content == "a\nb" && head.truncated_by == "lines",
        "truncate: 头部行数");
  check(head.total_lines == 3 && head.output_lines == 2, "truncate: 行数统计");

  auto tail = truncate_tail("a\nb\nc", 2, 100);
  check(tail.truncated && tail.content == "b\nc", "truncate: 尾部行数");

  head = truncate_head("12345\n67890", 10, 7);
  check(head.truncated && head.truncated_by == "bytes" && head.content == "12345",
        "truncate: 字节上限");

  head = truncate_head(std::string(20, 'x'), 10, 5);
  check(head.first_line_exceeds_limit && head.content.empty(), "truncate: 首行超限");

  tail = truncate_tail(std::string(20, 'x'), 10, 5);
  check(tail.last_line_partial && tail.content == "xxxxx", "truncate: 单行尾部");
}

void test_live_agent() {
  const char* key = std::getenv("DEEPSEEK_API_KEY");
  const char* enabled = std::getenv("PITH_LIVE_TESTS");
  if (key == nullptr || *key == '\0' || enabled == nullptr || std::string_view{enabled} != "1") {
    std::printf("SKIP: 未设置 DEEPSEEK_API_KEY 或 PITH_LIVE_TESTS=1，跳过真实工具测试\n");
    return;
  }

  TempDir dir;
  write_file(dir.path / "a.txt", "foo\n");

  auto session = pi::session::Session::create(dir.path / "tool-live.jsonl", pi::fs::to_utf8(dir.path));
  ToolRegistry registry;
  pi::tool::register_builtin_tools(registry);

  pi::provider::Config config;
  config.api_key = key;
  config.model = "deepseek-flash";
  config.timeout_ms = 180000;

  auto provider = pi::provider::make_openai_provider(config);
  pi::agent::AgentOptions options;
  options.system = "你是一个编码助手。必须使用提供的工具完成任务，不要凭空回答。";
  options.thinking = false;
  options.max_tokens = 1024;
  options.cwd = dir.path;

  pi::agent::AgentLoop loop(*provider, session, registry, options);
  const auto result = loop.run("请依次完成：1) 用 read 读取 a.txt；2) 用 edit 把 foo 改成 bar；"
                               "3) 用 bash 执行 cat a.txt 确认结果。");

  check(result.completed, "live tools: 完成");
  check(read_file(dir.path / "a.txt") == "bar\n", "live tools: 文件被修改");
  std::printf("live tools：%d 轮，文件内容=%s", result.turns,
              read_file(dir.path / "a.txt").c_str());
}

} // namespace

#if defined(_WIN32)
void test_bash_windows() {
  TempDir dir;
  pi::tool::BashTool bash;
  const auto ctx = context_for(dir.path);

  auto result = bash.execute(Json::parse(R"({"command":"Write-Output 'hi'"})"), ctx);
  check(!result.is_error && result.text == std::string("hi") + char(10), "bash(win): echo");

  result = bash.execute(Json::parse(R"({"command":"Write-Error 'err'; exit 3"})"), ctx);
  check(result.is_error, "bash(win): 非零退出标记错误");
  check(result.text.find("err") != std::string::npos, "bash(win): stderr 合并");
  check(result.details.value("exitCode", -1) == 3, "bash(win): 结构化退出码");

  result = bash.execute(Json::parse(R"({"command":"$PWD.Path"})"), ctx);
  check(result.text == pi::fs::to_utf8(std::filesystem::canonical(dir.path)) + char(10),
        "bash(win): cwd");

  const auto start = std::chrono::steady_clock::now();
  result = bash.execute(Json::parse(R"({"command":"Start-Sleep -Seconds 10","timeout":1})"), ctx);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();
  check(result.is_error && result.text.find("timed out") != std::string::npos,
        "bash(win): 超时");
  check(elapsed < 5000, "bash(win): 超时及时返回");

  result = bash.execute(Json::parse(R"({"command":"1..3000"})"), ctx);
  check(!result.is_error, "bash(win): 多行成功");
  check(result.text.starts_with(std::string("1001") + char(10)), "bash(win): 保留尾部 2000 行");
  check(result.text.find("of 3000") != std::string::npos, "bash(win): 行数提示");

  std::string streamed;
  const auto streamed_result = bash.execute_with_updates(
      Json::parse(R"({"command":"'stream-a'; Start-Sleep -Milliseconds 50; 'stream-b'"})"), ctx,
      [&](std::string_view chunk) { streamed.append(chunk); });
  check(!streamed_result.is_error && streamed_result.text.find("stream-a") != std::string::npos &&
            streamed_result.text.find("stream-b") != std::string::npos,
        "bash(win): 流式输出");
}
#endif

int main() {
  test_registry();
  test_tool_exposure_and_search();
  test_read();
  test_read_image();
  test_write();
  test_edit();
  test_edit_semantics();
  test_edit_fuzzy_and_diff();
  test_diff();
  test_sandbox_policy();
  test_bash_sandbox();
  test_read_limits();
  test_truncate();
#if defined(_WIN32)
  test_bash_windows();
#else
  test_bash();
  test_bash_full_output_error();
  test_bash_streaming();
#endif
  test_glob();
  test_find();
  test_find_ancestor_gitignore();
  test_ignore_files();
  test_ls();
  test_grep();
  test_live_agent();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("tool: all checks passed");
  return 0;
}
