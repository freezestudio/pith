#!/usr/bin/env bash
# 模块边界检查：禁止低层模块 include 高层模块。
#
# Phase 1 先严格约束 base / async / tool_api；其余模块仍允许互相引用，
# 后续每拆一个 target 就把白名单收紧一次。
#
# 用法：./scripts/check_boundaries.sh

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"

declare -A allowed
allowed[base]="base"
allowed[platform]="platform base"
allowed[async]="async base"
allowed[session]="session base"
allowed[config]="config base session platform"
allowed[protocol]="protocol base"
allowed[auth]="auth base config protocol provider platform"
allowed[provider]="provider protocol base platform"
allowed[tool_api]="tool_api base"
allowed[plugin]="plugin base tool_api platform"
allowed[tools]="tools tool_api base platform"
allowed[context]="context base config protocol session platform"
allowed[agent]="agent base context protocol session tool_api"
allowed[mcp]="mcp base protocol tool_api platform"
allowed[extension]="extension base protocol tool_api tools platform"
allowed[runtime]="runtime auth base config agent context extension mcp plugin protocol provider session tools"
allowed[rpc]="rpc base config agent context protocol provider runtime session"
allowed[tui]="tui base config context protocol provider session platform"
allowed[frontend_tui]="frontend_tui tui base config auth agent context plugin protocol provider runtime session tool_api platform"
allowed[cli]="cli async auth base config agent context mcp plugin protocol provider rpc runtime session tool_api tui frontend_tui platform"

known="base|platform|async|session|config|protocol|auth|provider|plugin|tool_api|tools|context|agent|mcp|extension|runtime|rpc|tui|frontend_tui|cli"

# 文件路径 -> 所属 target。
module_for_file() {
  case "$1" in
    src/frontend/tui/*) echo frontend_tui ;;
    *) local m="${1#src/}"; echo "${m%%/*}" ;;
  esac
}

# 头文件 -> 所属 target（协议类型在 provider/ 目录，但属于 protocol target）。
target_for_include() {
  case "$1" in
    provider/types.hpp|provider/http.hpp|provider/retry.hpp) echo protocol ;;
    frontend/tui/*) echo frontend_tui ;;
    *) echo "${1%%/*}" ;;
  esac
}

fail=0
while IFS= read -r file; do
  mod="$(module_for_file "$file")"
  [[ "$mod" == "main.cpp" ]] && continue
  [[ -z "${allowed[$mod]:-}" ]] && continue

  while IFS= read -r inc; do
    dep="$(target_for_include "$inc")"
    [[ "$dep" =~ ^($known)$ ]] || continue
    case " ${allowed[$mod]} " in
      *" $dep "*) ;;
      *)
        printf 'boundary: %s includes "%s" (module %s 只允许: %s)\n' \
          "$file" "$inc" "$mod" "${allowed[$mod]}"
        fail=1
        ;;
    esac
  done < <(sed -n 's/^#include "\([^"]*\)"/\1/p' "$file")
done < <(find src -type f \( -name '*.hpp' -o -name '*.cpp' \) | sort)

if [[ $fail -ne 0 ]]; then
  echo "boundary: 发现越界依赖" >&2
  exit 1
fi

echo "boundary: ok"
