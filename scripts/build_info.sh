#!/usr/bin/env bash
# 生成 build-info.json：版本、commit、编译器、依赖与构建时间。
# 依赖元数据由 CMake configure 写入 <build>/build-info-deps.json，
# 不在打包时调用 compiler/curl-config/ldd。
#
# 用法：scripts/build_info.sh <build-dir> [output.json]

set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${1:-$root/build}"
out="${2:-$root/dist/build-info.json}"
deps="$build_dir/build-info-deps.json"

binary="$build_dir/pith"
if [[ ! -x "$binary" ]]; then
  echo "build_info: 找不到可执行文件 $binary" >&2
  exit 1
fi
version="$("$binary" --version | awk '{print $2}')"
commit="$(git -C "$root" rev-parse --short HEAD 2>/dev/null || echo unknown)"
if [[ -z "$(git -C "$root" status --porcelain --untracked-files=no 2>/dev/null)" ]]; then
  dirty=false
else
  dirty=true
fi

mkdir -p "$(dirname "$out")"
python3 - "$out" "$version" "$commit" "$dirty" "$deps" <<'PY'
import datetime
import json
import os
import sys

out, version, commit, dirty, deps_path = sys.argv[1:6]
deps = {}
if os.path.isfile(deps_path):
    with open(deps_path, encoding="utf-8") as handle:
        deps = json.load(handle)

data = {
    "version": version,
    "commit": commit,
    "dirty": dirty == "true",
    "builtAt": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    "os": deps.get("os", "unknown"),
    "arch": deps.get("arch", "unknown"),
    "compiler": deps.get("compiler", "unknown"),
    "compilerVersion": deps.get("compilerVersion", "unknown"),
    "cxxStandard": deps.get("cxxStandard", "unknown"),
    "stdexecCommit": deps.get("stdexecCommit", "unknown"),
    "nlohmannJson": deps.get("nlohmannJson", "unknown"),
    "libcurl": deps.get("libcurl", "unknown"),
    "glibc": deps.get("glibc", "unknown"),
    "cmake": deps.get("cmake", "unknown"),
}
with open(out, "w", encoding="utf-8") as handle:
    json.dump(data, handle, ensure_ascii=False, indent=2, sort_keys=True)
    handle.write("\n")
PY
echo "build-info: $out"
