#include "cli/migrate.hpp"
#include "base/fs.hpp"

#include "config/paths.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace pi::cli {

namespace {

struct MigrateOptions {
  std::filesystem::path source;
  std::filesystem::path dest;
  bool apply = false;
  bool force = false;
  bool settings = false;
  bool models = false;
  bool mcp = false;
  bool auth = false;
  bool trust = false;
  bool keybindings = false;
  bool skills = false;
  bool prompts = false;
  bool themes = false;
  bool sessions = false;
  bool any_selected = false;
};

const char* kUsage = "用法: pith migrate --from-pi [选项]\n"
                     "\n"
                     "从 pi 的 agent 目录迁移到 pith（默认 ~/.pith）。默认 dry-run。\n"
                     "\n"
                     "选项:\n"
                     "  --from-pi              使用 pi 的 agent 目录（默认）\n"
                     "  --from <dir>           源目录\n"
                     "  --dest <dir>           目标目录（默认 PITH_AGENT_DIR 或 ~/.pith）\n"
                     "  --apply                真正写盘\n"
                     "  --force                覆盖目标已有文件\n"
                     "  --all                  迁移安全集合（settings/models/mcp/trust/\n"
                     "                         skills/prompts/themes/keybindings）\n"
                     "  --settings --models --mcp --trust --keybindings\n"
                     "  --skills --prompts --themes\n"
                     "  --auth                 复制凭证（单独确认）\n"
                     "  --sessions             复制会话（可能很大）\n";

bool take_value(int argc, char** argv, int& index, std::string& out) {
  if (index + 1 >= argc) {
    std::cerr << "pith: " << argv[index] << " 缺少参数\n";
    return false;
  }
  out = argv[++index];
  return true;
}

void select_safe_set(MigrateOptions& options) {
  options.settings = true;
  options.models = true;
  options.mcp = true;
  options.trust = true;
  options.keybindings = true;
  options.skills = true;
  options.prompts = true;
  options.themes = true;
}

void report(const MigrateOptions& options, const std::string& action,
            const std::filesystem::path& path) {
  std::cout << (options.apply ? "[apply] " : "[dry-run] ") << action << " " << pi::fs::to_utf8(path)
            << '\n';
}

bool copy_file(const MigrateOptions& options, const std::filesystem::path& source,
               const std::filesystem::path& dest) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(source, ec)) {
    return true;
  }
  if (std::filesystem::exists(dest, ec) && !options.force) {
    report(options, "skip existing", dest);
    return true;
  }
  report(options, "copy", dest);
  if (!options.apply) {
    return true;
  }
  std::filesystem::create_directories(dest.parent_path(), ec);
  if (ec) {
    std::cerr << "pith: 创建目录失败 " << pi::fs::to_utf8(dest.parent_path()) << ": " << ec.message()
              << '\n';
    return false;
  }
  if (options.force) {
    std::filesystem::remove(dest, ec);
    ec.clear();
  }
  std::filesystem::copy_file(source, dest, std::filesystem::copy_options::none, ec);
  if (ec) {
    std::cerr << "pith: 复制失败 " << pi::fs::to_utf8(source) << " -> " << pi::fs::to_utf8(dest) << ": "
              << ec.message() << '\n';
    return false;
  }
  if (dest.filename() == "auth.json") {
    std::filesystem::permissions(
        dest, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace, ec);
  }
  return true;
}

bool copy_tree(const MigrateOptions& options, const std::filesystem::path& source,
               const std::filesystem::path& dest) {
  std::error_code ec;
  if (!std::filesystem::is_directory(source, ec)) {
    return true;
  }
  bool ok = true;
  std::error_code iterate_ec;
  for (auto it = std::filesystem::recursive_directory_iterator(source, iterate_ec);
       it != std::filesystem::recursive_directory_iterator(); it.increment(iterate_ec)) {
    if (iterate_ec) {
      std::cerr << "pith: 遍历失败 " << pi::fs::to_utf8(source) << ": " << iterate_ec.message() << '\n';
      return false;
    }
    std::error_code file_ec;
    if (!it->is_regular_file(file_ec)) {
      continue;
    }
    // 不能使用 std::filesystem::relative：它会解析 symlink，可能把目标路径
    // 变成 ../.. 并写出目标目录。这里只做词法相对路径。
    const auto relative = it->path().lexically_relative(source);
    if (relative.empty()) {
      continue;
    }
    const auto first = relative.begin();
    if (first != relative.end() && *first == "..") {
      continue;
    }
    ok = copy_file(options, it->path(), dest / relative) && ok;
  }
  return ok;
}

int run(const MigrateOptions& options) {
  std::error_code ec;
  if (!std::filesystem::is_directory(options.source, ec)) {
    std::cerr << "pith: 源目录不存在: " << pi::fs::to_utf8(options.source) << '\n';
    return 1;
  }
  if (options.source == options.dest) {
    std::cerr << "pith: 源与目标相同，拒绝迁移\n";
    return 1;
  }
  report(options, "source", options.source);
  report(options, "dest", options.dest);

  bool ok = true;
  const auto file = [&](const char* name, bool selected) {
    if (selected) {
      ok = copy_file(options, options.source / name, options.dest / name) && ok;
    }
  };
  const auto dir = [&](const char* name, bool selected) {
    if (selected) {
      ok = copy_tree(options, options.source / name, options.dest / name) && ok;
    }
  };

  file("settings.json", options.settings);
  file("models.json", options.models);
  file("mcp.json", options.mcp);
  file("trust.json", options.trust);
  file("keybindings.json", options.keybindings);
  dir("skills", options.skills);
  dir("prompts", options.prompts);
  dir("themes", options.themes);
  file("auth.json", options.auth);
  if (options.auth) {
    std::cout << (options.apply ? "[apply] " : "[dry-run] ")
              << "warning: auth.json 含凭证，仅迁移到你信任的目标目录\n";
  }
  dir("sessions", options.sessions);

  // pi 的 TS extensions 与 pith JSON extensions 不兼容，始终跳过。
  if (std::filesystem::exists(options.source / "extensions", ec)) {
    std::cout << "[skip] pi extensions（格式不兼容，请手动转换）\n";
  }
  std::cout << (ok ? "完成" : "有错误") << '\n';
  return ok ? 0 : 1;
}

} // namespace

int run_migrate_command(int argc, char** argv) {
  MigrateOptions options;
  options.source = config::pi_agent_dir();
  options.dest = config::default_agent_dir();

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      std::cout << kUsage;
      return 0;
    }
    if (arg == "--from-pi") {
      continue;
    }
    if (arg == "--apply") {
      options.apply = true;
      continue;
    }
    if (arg == "--force") {
      options.force = true;
      continue;
    }
    if (arg == "--all") {
      select_safe_set(options);
      options.any_selected = true;
      continue;
    }
    if (arg == "--settings") {
      options.settings = true;
      options.any_selected = true;
      continue;
    }
    if (arg == "--models") {
      options.models = true;
      options.any_selected = true;
      continue;
    }
    if (arg == "--mcp") {
      options.mcp = true;
      options.any_selected = true;
      continue;
    }
    if (arg == "--auth") {
      options.auth = true;
      options.any_selected = true;
      continue;
    }
    if (arg == "--trust") {
      options.trust = true;
      options.any_selected = true;
      continue;
    }
    if (arg == "--keybindings") {
      options.keybindings = true;
      options.any_selected = true;
      continue;
    }
    if (arg == "--skills") {
      options.skills = true;
      options.any_selected = true;
      continue;
    }
    if (arg == "--prompts") {
      options.prompts = true;
      options.any_selected = true;
      continue;
    }
    if (arg == "--themes") {
      options.themes = true;
      options.any_selected = true;
      continue;
    }
    if (arg == "--sessions") {
      options.sessions = true;
      options.any_selected = true;
      continue;
    }
    std::string value;
    if (arg == "--from") {
      if (!take_value(argc, argv, i, value)) {
        return 2;
      }
      options.source = value;
      continue;
    }
    if (arg == "--dest") {
      if (!take_value(argc, argv, i, value)) {
        return 2;
      }
      options.dest = value;
      continue;
    }
    std::cerr << "pith: 未知 migrate 选项: " << arg << '\n' << kUsage;
    return 2;
  }

  if (!options.any_selected) {
    select_safe_set(options);
  }
  if (options.sessions) {
    std::cout << (options.apply ? "[apply] " : "[dry-run] ")
              << "warning: sessions 可能很大，且会混入 pith 会话列表\n";
  }
  return run(options);
}

} // namespace pi::cli
