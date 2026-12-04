#!/usr/bin/env bash
# 跨平台可移植性检查（Windows 移植的 S0 基线工具）。
#
# 规则（src/platform/ 是唯一豁免区）：
#   1. 禁止 include POSIX / Linux 头文件；
#   2. 禁止 path::native() / path::string() / generic_string()；
#   3. 禁止业务模块出现平台条件编译（_WIN32 / __APPLE__ / __linux__）；
#   4. 禁止直接使用 POSIX 进程/终端/动态库原语。
#
# 基线尚未清零，默认只报告（退出码 0）；P0 完成后用 --strict 接入 CI。
#
# 用法：./scripts/check_portability.sh [--strict]

set -uo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"

strict=0
if [[ "${1:-}" == "--strict" ]]; then
  strict=1
fi

files=$(git ls-files 'src/**/*.cpp' 'src/**/*.hpp' 'src/**/*.h' 'include/**/*.h' 'include/**/*.hpp' 2>/dev/null)
if [[ -z "$files" ]]; then
  files=$(find src include -type f \( -name '*.cpp' -o -name '*.hpp' -o -name '*.h' \))
fi
# 平台抽象层自身允许使用系统 API。
files=$(printf '%s\n' "$files" | grep -v '^src/platform/' || true)
# 路径↔UTF-8 的唯一转换层，允许在这里出现 native()。
files=$(printf '%s\n' "$files" | grep -v '^src/base/fs\.hpp$' || true)
# 公开插件 SDK 头需要按平台定义导出宏，是合法的单一条件编译点。
files=$(printf '%s\n' "$files" | grep -v '^include/pith/plugin/plugin_v1\.h$' || true)

if [[ -z "$files" ]]; then
  echo "portability: 没有可检查的文件" >&2
  exit 2
fi

total=0
fail=0

# count_rule <label> <extended-regex>
count_rule() {
  local label="$1"
  local pattern="$2"
  local out n
  out=$(printf '%s\n' "$files" | tr '\n' '\0' | xargs -0 grep -nE "$pattern" 2>/dev/null || true)
  n=0
  if [[ -n "$out" ]]; then
    n=$(printf '%s\n' "$out" | wc -l | tr -d ' ')
  fi
  total=$((total + n))
  if [[ "$n" -gt 0 ]]; then
    fail=1
  fi
  printf '%-56s %5d\n' "$label" "$n"
  if [[ "$n" -gt 0 ]]; then
    printf '%s\n' "$out" | head -n 5 | sed 's/^/    /'
    if [[ "$n" -gt 5 ]]; then
      printf '    …（共 %d 处）\n' "$n"
    fi
  fi
}

echo "== portability check（豁免区：src/platform/）=="
count_rule "POSIX/Linux 头文件" \
  '^[[:space:]]*#include[[:space:]]*<(unistd|sys/|termios|dlfcn|poll|fcntl|dirent|netinet|arpa/|linux/|pwd|utime|ifaddrs|signal)[^>]*>'
count_rule "path::native()/string()/generic_string()" \
  '\.native\(\)|\.generic_string\(\)|\.string\(\)'
count_rule "平台条件编译" \
  '^[[:space:]]*#[[:space:]]*(if|elif|ifdef).*(\b_WIN32\b|\b__APPLE__\b|\b__linux__\b)'
count_rule "POSIX 进程/终端/动态库原语" \
  '\b(setenv|unsetenv|fork|execv|execvp|execve|execl|execlp|dlopen|dlsym|dlclose|waitpid|mkstemp|setsid|tcgetattr|tcsetattr|isatty)\s*\('

echo "------------------------------------------------------------"
printf '合计待迁移点：%d\n' "$total"

if [[ "$strict" -eq 1 && "$fail" -ne 0 ]]; then
  echo "portability: 未通过（--strict）" >&2
  exit 1
fi

if [[ "$fail" -eq 0 ]]; then
  echo "portability: ok"
else
  echo "portability: 基线报告（未清零；--strict 会失败）"
fi
