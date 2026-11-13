#include "agent/loop.hpp"
#include "agent/tool.hpp"
#include "provider/openai.hpp"
#include "session/store.hpp"
#include "tool/bash.hpp"
#include "tool/builtin.hpp"
#include "tool/edit.hpp"
#include "tool/read.hpp"
#include "tool/write.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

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
  check(registry.size() == 4, "registry: 四个内置工具");
  check(registry.find("read") != nullptr, "registry: read");
  check(registry.find("write") != nullptr, "registry: write");
  check(registry.find("edit") != nullptr, "registry: edit");
  check(registry.find("bash") != nullptr, "registry: bash");
  check(registry.find("nope") == nullptr, "registry: 未知工具返回空");
  check(registry.specs().size() == 4, "registry: specs 数量");
}

void test_read() {
  TempDir dir;
  write_file(dir.path / "a.txt", "line1\nline2\nline3\nline4\n");
  pi::tool::ReadTool read;
  const auto ctx = context_for(dir.path);

  auto result = read.execute(Json::parse(R"({"path":"a.txt"})"), ctx);
  check(!result.is_error, "read: 成功");
  check(result.text == "line1\nline2\nline3\nline4\n", "read: 全文");

  result = read.execute(Json::parse(R"({"path":"a.txt","offset":2,"limit":2})"), ctx);
  check(result.text == "line2\nline3\n\n[1 more lines in file. Use offset=4 to continue.]",
        "read: offset/limit 与续读提示");

  result = read.execute(Json::parse(R"({"path":"a.txt","offset":10})"), ctx);
  check(result.is_error, "read: offset 越界报错");

  result = read.execute(Json::parse(R"({"path":"missing.txt"})"), ctx);
  check(result.is_error, "read: 文件不存在报错");

  result = read.execute(Json::parse(R"({"path":"."})"), ctx);
  check(result.is_error, "read: 目录报错");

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
  check(result.text.find("multiple occurrences") != std::string::npos, "edit: 多处文案");

  result =
      edit.execute(Json::parse(R"({"path":"c.txt","edits":[{"oldText":"","newText":"x"}]})"), ctx);
  check(result.is_error, "edit: 空 oldText 报错");

  result = edit.execute(Json::parse(R"({"path":"c.txt","edits":[]})"), ctx);
  check(result.is_error, "edit: 空 edits 报错");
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

  result = bash.execute(Json::parse(R"({"command":"true"})"), ctx);
  check(!result.is_error && result.text == "(no output)", "bash: 空输出");

  result = bash.execute(Json::parse(R"({"command":"pwd"})"), ctx);
  check(result.text == dir.path.native() + "\n", "bash: cwd");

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
  check(result.text.find("输出已截断") != std::string::npos, "bash: 大输出截断");
  check(result.text.size() < 100000, "bash: 截断后体积受限");
  check(!result.text.empty(), "bash: 大输出非空");
}

void test_live_agent() {
  const char* key = std::getenv("DEEPSEEK_API_KEY");
  const char* enabled = std::getenv("PI_CPP_LIVE_TESTS");
  if (key == nullptr || *key == '\0' || enabled == nullptr || std::string_view{enabled} != "1") {
    std::printf("SKIP: 未设置 DEEPSEEK_API_KEY 或 PI_CPP_LIVE_TESTS=1，跳过真实工具测试\n");
    return;
  }

  TempDir dir;
  write_file(dir.path / "a.txt", "foo\n");

  auto session = pi::session::Session::create(dir.path / "tool-live.jsonl", dir.path.native());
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

int main() {
  test_registry();
  test_read();
  test_write();
  test_edit();
  test_bash();
  test_live_agent();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("tool: all checks passed");
  return 0;
}
