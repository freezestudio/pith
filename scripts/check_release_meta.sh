#!/usr/bin/env bash
# 校验版本元数据一致性：
#   - CMakeLists.txt 的 project(VERSION)
#   - CHANGELOG.md 最新版本小节（不能还是“未发布”）
#   - 若在 tag 构建（GITHUB_REF_NAME=vX.Y.Z），三者必须一致
#
# 用法：./scripts/check_release_meta.sh

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"

cmake_version="$(awk '/^[[:space:]]*VERSION[[:space:]]+[0-9]/{print $2; exit}' CMakeLists.txt)"
if [[ -z "$cmake_version" ]]; then
  echo "check_release_meta: 无法从 CMakeLists.txt 解析 project(VERSION)" >&2
  exit 1
fi

changelog_version="$(grep -m 1 -E '^## [0-9]+\.[0-9]+\.[0-9]+' CHANGELOG.md |
  sed -E 's/^## ([0-9.]+).*/\1/')"
if [[ -z "$changelog_version" ]]; then
  echo "check_release_meta: CHANGELOG.md 没有版本小节（仍是未发布？）" >&2
  exit 1
fi

if [[ "$cmake_version" != "$changelog_version" ]]; then
  echo "check_release_meta: CMake=$cmake_version 与 CHANGELOG=$changelog_version 不一致" >&2
  exit 1
fi

tag="${GITHUB_REF_NAME:-}"
if [[ "$tag" == v* ]]; then
  tag_version="${tag#v}"
  if [[ "$tag_version" != "$cmake_version" ]]; then
    echo "check_release_meta: tag=$tag_version 与项目版本=$cmake_version 不一致" >&2
    exit 1
  fi
fi

echo "release-meta: ok ($cmake_version)"
