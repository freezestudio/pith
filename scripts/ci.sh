#!/usr/bin/env bash
# 本地/CI 通用构建与测试脚本。
#
#   ./scripts/ci.sh                    # C++26 + C++23
#   PICPP_CI_STDS=23 ./scripts/ci.sh   # 只跑 C++23
#   PICPP_WERROR=1 ./scripts/ci.sh     # 告警视为错误
#
# 可选环境变量：
#   PICPP_STDEXEC_DIR   本地 stdexec 源码目录（不设则走 FetchContent）
#   PICPP_GITHUB_MIRROR 覆盖镜像前缀（设为空字符串可直连）
#   PICPP_CI_BUILD_ROOT 构建目录根，默认 <repo>/.ci
#   PICPP_CI_JOBS       并行度，默认 nproc

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
stds="${PICPP_CI_STDS:-26 23}"
build_root="${PICPP_CI_BUILD_ROOT:-$root/.ci}"
if [[ -n "${PICPP_CI_JOBS:-}" ]]; then
  jobs="$PICPP_CI_JOBS"
elif command -v nproc >/dev/null 2>&1; then
  jobs="$(nproc)"
else
  jobs="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
fi

cmake_args=(-DPICPP_BUILD_TESTS=ON -DSTDEXEC_BUILD_EXAMPLES=OFF -DSTDEXEC_BUILD_TESTS=OFF)
if [[ -n "${PICPP_STDEXEC_DIR:-}" ]]; then
  cmake_args+=(-DPICPP_STDEXEC_DIR="$PICPP_STDEXEC_DIR")
fi
if [[ -n "${PICPP_GITHUB_MIRROR+x}" ]]; then
  cmake_args+=(-DPICPP_GITHUB_MIRROR="$PICPP_GITHUB_MIRROR")
fi
if [[ "${PICPP_WERROR:-0}" == "1" ]]; then
  cmake_args+=(-DPICPP_WERROR=ON)
fi
if [[ "${PICPP_CI_SANITIZE:-0}" == "1" ]]; then
  cmake_args+=(
    "-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer"
    "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined")
fi

mkdir -p "$build_root"

echo "== boundary check =="
"$root/scripts/check_boundaries.sh"

echo "== portability check（基线报告，暂不阻塞）=="
"$root/scripts/check_portability.sh" --strict

for std in $stds; do
  dir="$build_root/build-c++$std"
  echo "== configure/build C++$std -> $dir =="
  cmake -S "$root" -B "$dir" -DPICPP_STD="$std" "${cmake_args[@]}"
  cmake --build "$dir" -j"$jobs"
  echo "== test C++$std =="
  ctest --test-dir "$dir" --output-on-failure
  "$dir/pith" --selftest >/dev/null
done

# Python RPC SDK 的离线冒烟测试（不依赖网络或模型）。
if command -v python3 >/dev/null 2>&1; then
  echo "== python rpc sdk =="
  python3 "$root/sdk/python/test_pith_rpc.py"
fi

echo "ci: ok (standards: $stds)"
