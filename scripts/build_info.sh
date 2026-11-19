#!/usr/bin/env bash
# 生成 build-info.json：版本、commit、编译器、依赖与构建时间。
#
# 用法：scripts/build_info.sh <build-dir> [output.json]

set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${1:-$root/build}"
out="${2:-$root/dist/build-info.json}"

cache="$build_dir/CMakeCache.txt"
cache_raw() {
  sed -n "s/^$1=//p" "$cache" 2>/dev/null | head -n 1
}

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
compiler="$(cache_raw 'CMAKE_CXX_COMPILER:FILEPATH')"
compiler_version=""
if [[ -n "$compiler" && -x "$compiler" ]]; then
  compiler_version="$("$compiler" --version 2>/dev/null | head -n 1)"
fi
std="$(cache_raw 'PICPP_STD:STRING')"
stdexec_commit="$(cache_raw 'PICPP_STDEXEC_COMMIT:STRING')"
nlohmann_dir="$(cache_raw 'nlohmann_json_DIR:PATH')"
nlohmann_version="unknown"
if [[ -n "$nlohmann_dir" && -f "$nlohmann_dir/nlohmann_jsonConfigVersion.cmake" ]]; then
  nlohmann_version="$(sed -n 's/^set(PACKAGE_VERSION "\(.*\)")/\1/p' \
    "$nlohmann_dir/nlohmann_jsonConfigVersion.cmake" | head -n 1)"
fi
curl_version="$(curl-config --version 2>/dev/null || echo unknown)"
built_at="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
os_name="$(uname -s | tr '[:upper:]' '[:lower:]')"
arch="$(uname -m)"

mkdir -p "$(dirname "$out")"
python3 - "$out" "$version" "$commit" "$dirty" "$built_at" "$os_name" "$arch" \
  "$compiler" "$compiler_version" "$std" "$stdexec_commit" "$nlohmann_version" \
  "$curl_version" <<'PY'
import json, sys

(out, version, commit, dirty, built_at, os_name, arch, compiler, compiler_version,
 cxx_standard, stdexec_commit, nlohmann, libcurl) = sys.argv[1:14]
data = {
    "version": version,
    "commit": commit,
    "dirty": dirty == "true",
    "builtAt": built_at,
    "os": os_name,
    "arch": arch,
    "compiler": compiler,
    "compilerVersion": compiler_version,
    "cxxStandard": cxx_standard,
    "stdexecCommit": stdexec_commit,
    "nlohmannJson": nlohmann,
    "libcurl": libcurl,
}
with open(out, "w", encoding="utf-8") as f:
    json.dump(data, f, ensure_ascii=False, indent=2, sort_keys=True)
    f.write("\n")
PY
echo "build-info: $out"
