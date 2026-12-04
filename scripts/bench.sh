#!/usr/bin/env bash
# 构建并运行核心性能基准（非 CI 门禁）。
#
#   ./scripts/bench.sh             # 人读输出
#   ./scripts/bench.sh --check     # 与 bench/baseline.json 比较，超阈值告警
#   ./scripts/bench.sh --check --strict  # 回归时退出码 1（CI 门禁）
#
# 环境变量：
#   PICPP_STDEXEC_DIR   本地 stdexec 源码目录
#   PICPP_BENCH_BUILD_DIR  构建目录（默认 build-bench）
#   PICPP_JOBS          并行度
#   PITH_BENCH_BASELINE  基线文件（默认 bench/baseline.json）
#   PITH_BENCH_STRICT=1  --check 发现回归时退出码 1（等价于 --strict）

set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${PICPP_BENCH_BUILD_DIR:-$root/build-bench}"
if [[ -n "${PICPP_JOBS:-}" ]]; then
  jobs="$PICPP_JOBS"
elif command -v nproc >/dev/null 2>&1; then
  jobs="$(nproc)"
else
  jobs="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
fi
check=false
strict="${PITH_BENCH_STRICT:-0}"
for arg in "$@"; do
  case "$arg" in
    --check) check=true ;;
    --strict) strict=1 ;;
    -h|--help)
      sed -n '2,/^$/p' "$0" | sed '$d'
      exit 0
      ;;
    *)
      echo "bench: 未知参数: $arg（支持 --check / --strict）" >&2
      exit 2
      ;;
  esac
done

cmake_args=(
  -DCMAKE_BUILD_TYPE=Release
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

measure_startup() {
  python3 - "$1" <<'PY'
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
print("%.4f %.4f %.4f" % (statistics.median(samples), samples[0], samples[-1]))
PY
}

if [[ "$check" == true ]]; then
  json="$build_dir/bench.json"
  "$build_dir/bench/pith_bench" --json > "$json"
  read -r median min max < <(measure_startup "$build_dir/pith")
  baseline="${PITH_BENCH_BASELINE:-$root/bench/baseline.json}"
  status=0
  python3 - "$json" "$baseline" "$median" <<'PY' || status=$?

import json
import sys

data = json.load(open(sys.argv[1], encoding="utf-8"))
baseline = json.load(open(sys.argv[2], encoding="utf-8"))
data["startup_ms_median"] = float(sys.argv[3])
tolerance = float(baseline.get("tolerance", 1.0))
regressions = []
print("pith bench check: %s (%s)" % (data.get("version"), data.get("platform")))
print("%-28s %12s %12s %10s" % ("metric", "current", "baseline", "status"))
for name, spec in baseline.get("metrics", {}).items():
    current = data.get(name)
    if current is None:
        print("%-28s %12s %12s %10s" % (name, "-", spec.get("baseline"), "MISSING"))
        regressions.append(name)
        continue
    base = float(spec["baseline"])
    direction = spec.get("direction", "lower")
    if direction == "higher":
        limit = base / (1.0 + tolerance)
        bad = current < limit
    else:
        limit = base * (1.0 + tolerance)
        bad = current > limit
    status = "FAIL" if bad else "ok"
    if bad:
        regressions.append(name)
    print("%-28s %12.2f %12.2f %10s" % (name, current, base, status))
if regressions:
    print("regressions: " + ", ".join(regressions))
else:
    print("no regressions")
sys.exit(1 if regressions else 0)
PY
  if [[ $status -ne 0 && "$strict" != "1" ]]; then
    echo "bench: 检测到回归（非 strict 模式，仅告警；加 --strict 可设为门禁）"
    exit 0
  fi
  exit "$status"
fi

"$build_dir/bench/pith_bench"
read -r median min max < <(measure_startup "$build_dir/pith")
printf "startup        30 runs        %8.2f ms median  %7.2f min  %7.2f max\n" \
  "$median" "$min" "$max"
