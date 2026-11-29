#!/usr/bin/env bash
# 构建发布产物：Release + 静态 libstdc++/libgcc，输出 dist/pith-<version>-<os>-<arch>.tar.gz。
#
# 用法：
#   PICPP_STDEXEC_DIR=/path/to/stdexec ./scripts/release.sh
#
# 可选环境变量：
#   PICPP_RELEASE_BUILD_DIR  构建目录（默认 build-release）
#   PICPP_DIST_DIR           输出目录（默认 dist）
#   PICPP_JOBS               并行度（默认 nproc）

set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${PICPP_RELEASE_BUILD_DIR:-$root/build-release}"
dist_dir="${PICPP_DIST_DIR:-$root/dist}"
if [[ -n "${PICPP_JOBS:-}" ]]; then
  jobs="$PICPP_JOBS"
elif command -v nproc >/dev/null 2>&1; then
  jobs="$(nproc)"
else
  jobs="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
fi

cmake_args=(
  -DCMAKE_BUILD_TYPE=Release
  -DPICPP_BUILD_TESTS=ON
  -DPICPP_STATIC_RUNTIME=ON
  -DSTDEXEC_BUILD_EXAMPLES=OFF
  -DSTDEXEC_BUILD_TESTS=OFF
)
if [[ -n "${PICPP_STDEXEC_DIR:-}" ]]; then
  cmake_args+=(-DPICPP_STDEXEC_DIR="$PICPP_STDEXEC_DIR")
fi
if [[ -n "${PICPP_GITHUB_MIRROR+x}" ]]; then
  cmake_args+=(-DPICPP_GITHUB_MIRROR="$PICPP_GITHUB_MIRROR")
fi

echo "== configure $build_dir =="
cmake -S "$root" -B "$build_dir" "${cmake_args[@]}"
echo "== build =="
cmake --build "$build_dir" -j"$jobs"
echo "== test（发布前必须全绿）=="
ctest --test-dir "$build_dir" --output-on-failure

binary="$build_dir/pith"
version="$("$binary" --version | awk '{print $2}')"
os="$(uname -s | tr '[:upper:]' '[:lower:]')"
arch="$(uname -m)"
package="pith-$version-$os-$arch"
stage="$dist_dir/$package"

rm -rf "$stage"
mkdir -p "$stage"
cp "$binary" "$stage/pith"
cp "$root/README.md" "$root/NOTICE" "$stage/"
cp -R "$root/docs" "$stage/docs"
"$root/scripts/build_info.sh" "$build_dir" "$dist_dir/$package.build-info.json"
cp "$dist_dir/$package.build-info.json" "$stage/build-info.json"

if command -v strip >/dev/null 2>&1; then
  strip "$stage/pith"
fi

"$root/scripts/sbom.sh" "$build_dir" "$stage/pith" "$dist_dir/$package.cdx.json"
cp "$dist_dir/$package.cdx.json" "$stage/sbom.cdx.json"

mkdir -p "$dist_dir"
tar -czf "$dist_dir/$package.tar.gz" -C "$dist_dir" "$package"
if command -v sha256sum >/dev/null 2>&1; then
  (cd "$dist_dir" && sha256sum "$package.tar.gz" > "$package.tar.gz.sha256")
elif command -v shasum >/dev/null 2>&1; then
  # macOS 默认没有 sha256sum；shasum 的输出格式与 sha256sum 兼容。
  (cd "$dist_dir" && shasum -a 256 "$package.tar.gz" > "$package.tar.gz.sha256")
fi

# 可选：Ed25519 签名（PITH_SIGNING_SEED 为 base64 32 字节种子）。
if [[ -n "${PITH_SIGNING_SEED:-}" ]]; then
  key_id="${PITH_SIGNING_KEY_ID:-pith-release}"
  "$binary" sign "$dist_dir/$package.tar.gz" --seed "$PITH_SIGNING_SEED" --key-id "$key_id" \
    --out "$dist_dir/$package.tar.gz.sig.json"
else
  echo "warning: 未设置 PITH_SIGNING_SEED，发布产物未签名（仅限本地验证）" >&2
fi

size="$(ls -lh "$dist_dir/$package.tar.gz" | awk '{print $5}')"
echo "release: $dist_dir/$package.tar.gz ($size)"
"$stage/pith" --version
