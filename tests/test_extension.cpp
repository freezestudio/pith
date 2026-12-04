#include "extension/extension.hpp"
#include "base/fs.hpp"

#include "tool_api/tool.hpp"
#include "session/store.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pith-extension-test-" + pi::session::generate_entry_id());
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

void test_extension_load_and_tools() {
  TempDir dir;
  const auto after_file = dir.path / "after.log";
  const auto manifest = dir.path / "extensions" / "demo.json";
#if defined(_WIN32)
  const std::string manifest_text =
      R"json({
    "name": "demo",
    "tools": [
      {"name": "demo_tool", "description": "Demo tool", "command": "Write-Output EXT-OK"},
      {"name": "args_tool", "description": "Args tool", "command": "Get-Content -Raw $env:PITH_TOOL_ARGS_FILE"}
    ],
    "commands": [
      {"name": "demo", "description": "Demo command", "prompt": "DEMO $@"}
    ],
    "hooks": {
      "beforeTool": "if ($env:PITH_TOOL_NAME -eq 'blocked') { Write-Output DENIED; exit 2 }",
      "afterTool": "Add-Content -Path ')json" +
      pi::fs::to_generic_utf8(after_file) + R"json(' -Value $env:PITH_TOOL_NAME"
    }
})json";
#else
  const std::string manifest_text =
      R"json({
    "name": "demo",
    "tools": [
      {"name": "demo_tool", "description": "Demo tool", "command": "echo EXT-OK"},
      {"name": "args_tool", "description": "Args tool", "command": "cat \"$PITH_TOOL_ARGS_FILE\""}
    ],
    "commands": [
      {"name": "demo", "description": "Demo command", "prompt": "DEMO $@"}
    ],
    "hooks": {
      "beforeTool": "if [ \"$PITH_TOOL_NAME\" = \"blocked\" ]; then echo DENIED; exit 2; fi",
      "afterTool": "echo \"$PITH_TOOL_NAME\" >> )json" +
      pi::fs::to_generic_utf8(after_file) + R"json("
    }
})json";
#endif
  write_file(manifest, manifest_text);

  const auto set = pi::extension::load({}, {}, {}, false, {pi::fs::to_utf8(manifest)}, true);
  check(set.warnings.empty(), "extension: 无警告");
  check(set.tools.size() == 2, "extension: 工具数量");
  check(set.commands.size() == 1 && set.commands[0].name == "demo", "extension: 命令");
  check(set.hooks.before_tool.size() == 1 && set.hooks.after_tool.size() == 1, "extension: hooks");

  auto echo = pi::extension::make_tool(set.tools[0]);
  auto result = echo->execute(pi::provider::Json::object(), pi::agent::ToolContext{});
  check(!result.is_error && result.text.find("EXT-OK") != std::string::npos,
        "extension: 工具执行");

  auto args_tool = pi::extension::make_tool(set.tools[1]);
  result = args_tool->execute(pi::provider::Json{{"x", 1}}, pi::agent::ToolContext{});
  check(!result.is_error && result.text.find("\"x\":1") != std::string::npos,
        "extension: 参数文件");

  const auto before = pi::extension::make_before_hook(set.hooks, dir.path);
  const auto denied = before("blocked", pi::provider::Json::object());
  check(denied.has_value() && denied->find("DENIED") != std::string::npos,
        "extension: before hook 拒绝");
  check(!before("allowed", pi::provider::Json::object()).has_value(),
        "extension: before hook 放行");

  const auto after = pi::extension::make_after_hook(set.hooks, dir.path);
  after("demo_tool", pi::provider::Json::object(), pi::agent::ToolResult{"ok", false, {}});
  check(read_file(after_file).find("demo_tool") != std::string::npos, "extension: after hook");
}

} // namespace

int main() {
  test_extension_load_and_tools();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d 项失败\n", g_failures);
    return 1;
  }
  std::puts("extension: all checks passed");
  return 0;
}
