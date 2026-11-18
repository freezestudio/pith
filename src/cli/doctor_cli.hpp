#pragma once

// `pith doctor`：环境、配置、凭据、模型、MCP、插件与资源的一站式体检。

#include "base/json.hpp"

#include <filesystem>
#include <string>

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

// argv[0] == "doctor"。
int run_doctor_command(int argc, char** argv);

} // namespace pi::cli
