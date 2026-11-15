#pragma once

// pith migrate：从 pi 的 agent 目录选择性复制配置/资源。
// 默认 dry-run，只有 --apply 才写盘；不覆盖已有文件，除非 --force。

namespace pi::cli {

// argv 以 "migrate" 开头（argc/argv 与 main 一致）。
int run_migrate_command(int argc, char** argv);

} // namespace pi::cli
