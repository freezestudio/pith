#!/usr/bin/env bash
# 安装 pith 到 PITH_INSTALL_PREFIX/bin（默认 ~/.local/bin）。
#
# 用法：
#   ./scripts/install.sh                  # 优先 dist/*.tar.gz，其次 build/pith
#   ./scripts/install.sh dist/pith-....tar.gz
#   ./scripts/install.sh ./build/pith
#   ./scripts/install.sh --uninstall

set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
prefix="${PITH_INSTALL_PREFIX:-$HOME/.local}"
bin_dir="$prefix/bin"
target="$bin_dir/pith"

if [[ "${1:-}" == "--uninstall" ]]; then
  rm -f "$target"
  echo "removed $target"
  exit 0
fi

source_path="${1:-}"
tmp=""
cleanup() {
  if [[ -n "$tmp" ]]; then
    rm -rf "$tmp"
  fi
}
trap cleanup EXIT

binary=""
if [[ -n "$source_path" ]]; then
  if [[ -d "$source_path" && -x "$source_path/pith" ]]; then
    binary="$source_path/pith"
  elif [[ -f "$source_path" && "$source_path" == *.tar.gz ]]; then
    tmp="$(mktemp -d "${TMPDIR:-/tmp}/pith-install-XXXXXX")"
    tar -xzf "$source_path" -C "$tmp"
    binary="$(find "$tmp" -type f -name pith -perm -u+x | head -n 1)"
  elif [[ -f "$source_path" ]]; then
    binary="$source_path"
  else
    echo "找不到安装源: $source_path" >&2
    exit 2
  fi
else
  tarball="$(find "$root/dist" -maxdepth 1 -type f -name 'pith-*.tar.gz' 2>/dev/null | sort | tail -n 1)"
  if [[ -n "$tarball" ]]; then
    tmp="$(mktemp -d "${TMPDIR:-/tmp}/pith-install-XXXXXX")"
    tar -xzf "$tarball" -C "$tmp"
    binary="$(find "$tmp" -type f -name pith -perm -u+x | head -n 1)"
  elif [[ -x "$root/build/pith" ]]; then
    binary="$root/build/pith"
  else
    echo "没有可安装的 pith；先运行 ./scripts/release.sh 或 cmake --build build" >&2
    exit 2
  fi
fi

if [[ -z "$binary" || ! -f "$binary" ]]; then
  echo "安装源中没有 pith 可执行文件" >&2
  exit 2
fi

mkdir -p "$bin_dir"
install -m 0755 "$binary" "$target"
echo "installed $target"
case ":$PATH:" in
  *":$bin_dir:"*) ;;
  *) echo "提示: $bin_dir 不在 PATH 中" ;;
esac
