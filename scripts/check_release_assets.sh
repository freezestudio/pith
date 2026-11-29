#!/usr/bin/env bash
# 校验发布资产：tar.gz、sha256、build-info、SBOM，可选 Ed25519 签名。
#
# 用法：
#   ./scripts/check_release_assets.sh <asset-dir> <version> [--key <public-key>]
#
# 例：
#   ./scripts/check_release_assets.sh dist 0.1.12 \
#     --key release/pith-release.pub

set -euo pipefail

dir="${1:?用法: check_release_assets.sh <asset-dir> <version> [--key <public-key>]}"
version="${2:?缺少 version}"
key=""
shift 2
while [[ $# -gt 0 ]]; do
  case "$1" in
    --key)
      key="${2:?--key 需要公钥路径}"
      shift 2
      ;;
    *)
      echo "未知参数: $1" >&2
      exit 2
      ;;
  esac
done

if [[ ! -d "$dir" ]]; then
  echo "check_release_assets: 目录不存在: $dir" >&2
  exit 2
fi

shopt -s nullglob
packages=("$dir"/pith-"$version"-*.tar.gz)
if [[ ${#packages[@]} -eq 0 ]]; then
  echo "check_release_assets: 没有找到 pith-$version-*.tar.gz" >&2
  exit 2
fi

fail=0
check() {
  if ! "$@"; then
    echo "FAIL: $*" >&2
    fail=1
  fi
}

for package in "${packages[@]}"; do
  name="$(basename "$package")"
  echo "== $name =="

  sha="$package.sha256"
  if [[ ! -f "$sha" ]]; then
    echo "FAIL: 缺少 $name.sha256" >&2
    fail=1
  elif command -v sha256sum >/dev/null 2>&1; then
    check bash -c 'cd "$1" && sha256sum -c "$2"' _ "$dir" "$(basename "$sha")"
  elif command -v shasum >/dev/null 2>&1; then
    check bash -c 'cd "$1" && shasum -a 256 -c "$2"' _ "$dir" "$(basename "$sha")"
  else
    echo "FAIL: 没有 sha256sum/shasum" >&2
    fail=1
  fi

  tmp="$(mktemp -d "${TMPDIR:-/tmp}/pith-asset-check-XXXXXX")"
  if ! tar -xzf "$package" -C "$tmp"; then
    echo "FAIL: 解压失败 $name" >&2
    fail=1
    rm -rf "$tmp"
    continue
  fi
  bin="$(find "$tmp" -type f -name pith -perm -u+x | head -n 1)"
  if [[ -z "$bin" ]]; then
    echo "FAIL: 包内没有 pith 可执行文件" >&2
    fail=1
  else
    out="$("$bin" --version)"
    if [[ "$out" != *"$version"* ]]; then
      echo "FAIL: pith --version 输出 '$out'，期望包含 $version" >&2
      fail=1
    fi
    "$bin" --selftest >/dev/null || {
      echo "FAIL: pith --selftest 失败" >&2
      fail=1
    }
  fi

  base="${package%.tar.gz}"
  info="$base.build-info.json"
  if [[ ! -f "$info" ]]; then
    echo "FAIL: 缺少 $(basename "$info")" >&2
    fail=1
  else
    python3 - "$info" "$version" <<'PY' || fail=1
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
if d.get("version") != sys.argv[2]:
    print(f"FAIL: build-info version={d.get('version')} 期望 {sys.argv[2]}", file=sys.stderr)
    raise SystemExit(1)
PY
  fi

  sbom="$base.cdx.json"
  if [[ ! -f "$sbom" ]]; then
    echo "FAIL: 缺少 $(basename "$sbom")" >&2
    fail=1
  else
    python3 - "$sbom" "$version" <<'PY' || fail=1
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
if d.get("bomFormat") != "CycloneDX":
    print("FAIL: SBOM bomFormat 不是 CycloneDX", file=sys.stderr)
    raise SystemExit(1)
if d.get("metadata", {}).get("component", {}).get("version") != sys.argv[2]:
    print("FAIL: SBOM 版本不匹配", file=sys.stderr)
    raise SystemExit(1)
if not d.get("components") or not d.get("dependencies"):
    print("FAIL: SBOM components/dependencies 为空", file=sys.stderr)
    raise SystemExit(1)
PY
  fi

  sig="$package.sig.json"
  if [[ -n "$key" ]]; then
    if [[ ! -f "$sig" ]]; then
      echo "FAIL: 缺少 $(basename "$sig")" >&2
      fail=1
    elif [[ -z "$bin" ]]; then
      echo "FAIL: 无法验签（包内没有 pith）" >&2
      fail=1
    else
      check "$bin" verify "$package" --sig "$sig" --key "$key"
    fi
  elif [[ ! -f "$sig" ]]; then
    echo "note: 未提供 --key，跳过签名校验（未签名本地包）"
  fi

  rm -rf "$tmp"
done

if [[ $fail -ne 0 ]]; then
  echo "release-assets: FAILED" >&2
  exit 1
fi
echo "release-assets: ok (${#packages[@]} package(s))"
