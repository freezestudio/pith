# 依赖：全部锁定版本/commit，避免上游漂移

include(FetchContent)

find_package(Threads REQUIRED)

# libcurl：系统包（Ubuntu: libcurl4-openssl-dev）。README 声明 8.x；
# 低版本缺少本项目依赖的 TLS/重定向行为，直接拒绝。
find_package(CURL 8 REQUIRED)

# nlohmann/json：系统包（Ubuntu: nlohmann-json3-dev）。
find_package(nlohmann_json 3.11 REQUIRED)

# ---------------------------------------------------------------------------
# stdexec：C++26 P2300 参考实现
#
# 注意：
#   1. stdexec 仍是 experimental，API 可能变，因此锁 commit。
#   2. 若本机已有源码，用 -DPICPP_STDEXEC_DIR=/path/to/stdexec 可避免重复下载。
#   3. GitHub 访问统一走镜像，可通过 -DPICPP_GITHUB_MIRROR= 置空走直连。
# ---------------------------------------------------------------------------
set(PICPP_STDEXEC_COMMIT "8b2019b53e964df20e844cd35943644e1eebf17c"
    CACHE STRING "stdexec 锁定的 commit")

set(PICPP_GITHUB_MIRROR "https://cfgh.ikgy.top"
    CACHE STRING "GitHub 镜像前缀；置空则直连 github.com")

set(PICPP_STDEXEC_DIR ""
    CACHE PATH "本地 stdexec 源码目录（优先于下载）")

# stdexec 自身会通过 cmake/RAPIDS.cmake 直接下载 rapids-cmake（硬编码 github.com）。
# 同一镜像前缀下提前指定 archive，避免 CI/受限网络卡在直连 GitHub。
if(PICPP_GITHUB_MIRROR AND NOT rapids-cmake-url)
  set(_rapids_cmake_direct
      "https://github.com/rapidsai/rapids-cmake/archive/refs/heads/branch-24.02.zip")
  # 镜像优先；镜像 429/超时时 FetchContent 会尝试第二个 URL。
  set(rapids-cmake-url
      "${PICPP_GITHUB_MIRROR}/${_rapids_cmake_direct};${_rapids_cmake_direct}"
      CACHE STRING "rapids-cmake 下载地址（stdexec 依赖）")
endif()

if(PICPP_STDEXEC_DIR)
  message(STATUS "stdexec: 使用本地源码 ${PICPP_STDEXEC_DIR}")
  add_subdirectory(${PICPP_STDEXEC_DIR}
                   ${CMAKE_BINARY_DIR}/_deps/stdexec-build
                   EXCLUDE_FROM_ALL)
else()
  # 用 archive 代替 git clone：镜像下 clone 可能卡住，tarball 更快且体积固定。
  set(_stdexec_archive
      "https://github.com/NVIDIA/stdexec/archive/${PICPP_STDEXEC_COMMIT}.tar.gz")
  set(_stdexec_url "${_stdexec_archive}")
  if(PICPP_GITHUB_MIRROR)
    set(_stdexec_url "${PICPP_GITHUB_MIRROR}/${_stdexec_archive};${_stdexec_archive}")
  endif()
  FetchContent_Declare(stdexec
    URL                 ${_stdexec_url}
    URL_HASH            SHA256=b6b461b7d621defe215d7e57f4d4d76fd60512fc9d0af4ac856b492a0535f6c7
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(stdexec)
endif()

# ---------------------------------------------------------------------------
# build-info 依赖元数据：configure 时从 CMake/包信息生成，避免发布脚本
# 运行时调用 compiler/curl-config/ldd。
# ---------------------------------------------------------------------------
set(PITH_DEPS_COMPILER "${CMAKE_CXX_COMPILER}")
set(PITH_DEPS_COMPILER_VERSION "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
set(PITH_DEPS_CXX_STANDARD "${PICPP_STD}")
set(PITH_DEPS_STDEXEC_COMMIT "${PICPP_STDEXEC_COMMIT}")
set(PITH_DEPS_NLOHMANN "${nlohmann_json_VERSION}")
if(NOT PITH_DEPS_NLOHMANN)
  set(PITH_DEPS_NLOHMANN "unknown")
endif()
set(PITH_DEPS_CURL "${CURL_VERSION_STRING}")
if(NOT PITH_DEPS_CURL)
  find_program(PITH_CURL_CONFIG curl-config)
  if(PITH_CURL_CONFIG)
    execute_process(COMMAND ${PITH_CURL_CONFIG} --version
                    OUTPUT_VARIABLE _pith_curl_line
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                    ERROR_QUIET)
    string(REGEX REPLACE "^libcurl " "" PITH_DEPS_CURL "${_pith_curl_line}")
  endif()
endif()
if(NOT PITH_DEPS_CURL)
  set(PITH_DEPS_CURL "unknown")
endif()
set(PITH_DEPS_GLIBC "unknown")
find_program(PITH_GETCONF getconf)
if(PITH_GETCONF)
  execute_process(COMMAND ${PITH_GETCONF} GNU_LIBC_VERSION
                  OUTPUT_VARIABLE _pith_glibc_line
                  OUTPUT_STRIP_TRAILING_WHITESPACE
                  ERROR_QUIET)
  if(_pith_glibc_line MATCHES "glibc ([0-9.]+)")
    set(PITH_DEPS_GLIBC "${CMAKE_MATCH_1}")
  endif()
endif()
string(TOLOWER "${CMAKE_SYSTEM_NAME}" PITH_DEPS_OS)
set(PITH_DEPS_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
configure_file(
  "${CMAKE_CURRENT_LIST_DIR}/build_info_deps.json.in"
  "${CMAKE_BINARY_DIR}/build-info-deps.json"
  @ONLY)
