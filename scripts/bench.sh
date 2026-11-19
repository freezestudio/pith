#!/usr/bin/env bash
# 构建并运行核心性能基准（非 CI 门禁）。
#
# 用法：PICPP_STDEXEC_DIR=/path/to/stdexec ./scripts/bench.sh

set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${PICPP_BENCH_BUILD_DIR:-$root/build-bench}"
jobs="${PICPP_JOBS:-$(nproc)}"

cmake_args=(
  -DCMAKE_BUILD_TYPE=Release
  -DPICPP_WERROR=ON
  -DPICPP_BUILD_TESTS=ON
  -DPICPP_BUILD_BENCH=ON
  -DSTDEXEC_BUILD_EXAMPLES=OFF
  -DSTDEXEC_BUILD_TESTS=OFF
)
if [[ -n "${PICPP_STDEXEC_DIR:-}" ]]; then
  cmake_args+=(-DPICPP_STDEXEC_DIR="$PICPP_STDEXEC_DIR")
fi

cmake -S "$root" -B "$build_dir" "${cmake_args[@]}" >/dev/null
cmake --build "$build_dir" --target pith_bench pith -j"$jobs" >/dev/null

"$build_dir/bench/pith_bench"

python3 - "$build_dir/pith" <<'PY'
import statistics
import subprocess
import sys
import time

binary = sys.argv[1]
samples = []
for _ in range(30):
    start = time.perf_counter()
    subprocess.run([binary, "--version"], stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL, check=True)
    samples.append((time.perf_counter() - start) * 1000.0)
samples.sort()
print("startup        30 runs        %8.2f ms median  %7.2f min  %7.2f max" % (
    statistics.median(samples), samples[0], samples[-1]))
PY
