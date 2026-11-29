#!/usr/bin/env bash
# 安装/导出冒烟：把构建产物安装到临时前缀，并用 find_package(pith)
# 编译一个最小消费者，验证公共头、导出 target 与版本宏。
#
# 用法：./scripts/check_install.sh [build-dir]

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${1:-$root/build}"
prefix="$(mktemp -d "${TMPDIR:-/tmp}/pith-install-check-XXXXXX")"
cleanup() {
  rm -rf "$prefix"
}
trap cleanup EXIT

if [[ ! -f "$build_dir/CMakeCache.txt" ]]; then
  echo "check_install: 找不到构建目录 $build_dir" >&2
  exit 2
fi

echo "== install -> $prefix =="
cmake --install "$build_dir" --prefix "$prefix" >/dev/null
if [[ ! -x "$prefix/bin/pith" ]]; then
  echo "check_install: 未安装 pith 可执行文件" >&2
  exit 1
fi
"$prefix/bin/pith" --version

consumer="$prefix/consumer"
mkdir -p "$consumer"
cat > "$consumer/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.28)
project(pith_consumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(pith CONFIG REQUIRED)
add_executable(pith_consumer main.cpp)
target_link_libraries(pith_consumer PRIVATE pith::pith_plugin)
CMAKE

cat > "$consumer/main.cpp" <<'CPP'
#include "base/error.hpp"
#include "base/version.hpp"
#include "plugin/host.hpp"
#include "tool/builtin.hpp"
#include "tool_api/tool.hpp"

#include <cstdio>
#include <string>

int main() {
  pi::Result<int> value = 42;
  if (!value) {
    return 1;
  }
  std::printf("pith %s consumer=%d\n", PITH_VERSION, *value);
  return std::string{PITH_VERSION}.empty() ? 1 : 0;
}
CPP

cmake -S "$consumer" -B "$consumer/build" -DCMAKE_PREFIX_PATH="$prefix" >/dev/null
cmake --build "$consumer/build" -j2 >/dev/null
"$consumer/build/pith_consumer"

echo "install-check: ok"
