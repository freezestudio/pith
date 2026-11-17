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
allowed[session]="session"
allowed[protocol]="protocol base"
allowed[provider]="provider protocol base"
allowed[tool_api]="tool_api base"
allowed[tools]="tools tool_api base"
allowed[context]="context base protocol session"
allowed[agent]="agent base context protocol session tool_api"
allowed[mcp]="mcp base protocol tool_api"
allowed[extension]="extension base protocol tool_api tools"
# runtime 暂时直接包含 cli/args、auth、paths、file_args、tool_filter；
# Phase 3 会把这些配置/凭据代码迁到 config/ 与 auth/。
allowed[runtime]="runtime base agent cli context extension mcp protocol provider session tools"
allowed[rpc]="rpc base agent context protocol provider runtime session"
allowed[tui]="tui base agent cli context protocol provider runtime session tool_api"
allowed[cli]="cli async base agent context mcp protocol provider rpc runtime session tui"

known="base|async|session|protocol|provider|tool_api|tools|context|agent|mcp|extension|runtime|rpc|tui|cli"

# 文件路径 -> 所属 target（部分文件已迁入 runtime，但目录仍是 cli）。
module_for_file() {
  case "$1" in
    src/cli/args.cpp|src/cli/auth.cpp|src/cli/file_args.cpp|src/cli/oauth.cpp|src/cli/paths.cpp|src/cli/tool_filter.cpp)
      echo runtime ;;
    *) local m="${1#src/}"; echo "${m%%/*}" ;;
  esac
}

# 头文件 -> 所属 target（协议类型在 provider/ 目录，但属于 protocol target）。
target_for_include() {
  case "$1" in
    provider/types.hpp|provider/http.hpp|provider/retry.hpp) echo protocol ;;
    cli/args.hpp|cli/auth.hpp|cli/oauth.hpp|cli/paths.hpp|cli/file_args.hpp|cli/tool_filter.hpp)
      echo runtime ;;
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
