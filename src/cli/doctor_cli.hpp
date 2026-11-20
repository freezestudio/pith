#pragma once

// `pith doctor`：环境、配置、凭据、模型、MCP、插件与资源的一站式体检。

#include "base/json.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace pi::cli {

struct DoctorReport {
  std::string text;
  Json json = Json::object();
  int warnings = 0;
  int errors = 0;
};

// 纯本地检查：不发起网络请求，不创建/修改文件。
[[nodiscard]] DoctorReport collect_doctor(const std::filesystem::path& cwd,
                                          const std::filesystem::path& agent_dir);

// 安全修复：创建缺失的 agent/sessions 目录；返回实际执行的动作。
// 不修改配置、不信任项目、不触碰凭据。
// init_settings=true 时，若 settings.json 不存在则写入最小默认模板；
// fix_trust=true 时，损坏的 plugin-keys.json 备份为 .bak-<epoch> 后重建空信任库；
// fix_settings=true 时，损坏的 settings.json 备份后写入默认模板；
// 已有文件永不覆盖。
[[nodiscard]] std::vector<std::string>
apply_doctor_fixes(const std::filesystem::path& cwd, const std::filesystem::path& agent_dir,
                   bool init_settings = false, bool fix_trust = false,
                   bool fix_settings = false);

// argv[0] == "doctor"。
int run_doctor_command(int argc, char** argv);

} // namespace pi::cli
