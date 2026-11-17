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
allowed[async]="async base"
allowed[tool_api]="tool_api base"
# 其余模块暂不约束（Phase 2 起逐步收紧）。
allowed[agent]="agent base async tool_api context provider session tool"
allowed[context]="context base provider session"
allowed[session]="session base"
allowed[provider]="provider base"
allowed[tool]="tool base tool_api agent provider"
allowed[mcp]="mcp base tool_api agent provider"
allowed[extension]="extension base tool_api agent provider tool"
allowed[rpc]="rpc base agent context provider session cli tool_api"
allowed[tui]="tui base agent context provider session cli util tool_api"
allowed[cli]="cli base async agent context extension mcp provider rpc session tool tool_api tui"

known="base|async|tool_api|agent|cli|context|extension|mcp|provider|rpc|session|tool|tui"

fail=0
while IFS= read -r file; do
  mod="${file#src/}"
  mod="${mod%%/*}"
  [[ "$mod" == "main.cpp" ]] && continue
  [[ -z "${allowed[$mod]:-}" ]] && continue

  while IFS= read -r inc; do
    dep="${inc%%/*}"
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
