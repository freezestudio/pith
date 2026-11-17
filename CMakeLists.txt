cmake_minimum_required(VERSION 3.28)

project(pith
  VERSION 0.1.0
  DESCRIPTION "C++ port of the pi agent harness"
  LANGUAGES CXX)

# ---- 标准：默认 C++26，可用 -DPICPP_STD=23 回退 ----
set(PICPP_STD "26" CACHE STRING "C++ 标准（26 或 23）")
set(CMAKE_CXX_STANDARD ${PICPP_STD})
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(PICPP_BUILD_TESTS "构建测试" ON)
option(PICPP_WERROR "警告视为错误" OFF)
option(PICPP_STATIC_RUNTIME "静态链接 libstdc++/libgcc（发布产物用）" OFF)

include(cmake/Dependencies.cmake)
include(cmake/PithModule.cmake)
include(GNUInstallDirs)

# ---------------------------------------------------------------------------
# 模块化 target（Phase 1）
#
# 依赖方向：
#   pith_base <- pith_async
#   pith_base <- pith_tool_api
#   pith_base/pith_async/pith_tool_api <- pith_core（其余业务模块）
# ---------------------------------------------------------------------------
pith_add_module(pith_base STATIC
  SOURCES
    src/base/aws_sign.cpp
    src/base/crypto.cpp
    src/base/glob.cpp
    src/base/image.cpp
    src/base/sse.cpp
    src/base/utf8.cpp
  DEPS
    nlohmann_json::nlohmann_json
  STD_PCH)

pith_add_module(pith_async STATIC
  SOURCES
    src/async/runtime.cpp
  DEPS
    STDEXEC::stdexec
    Threads::Threads
  STDEXEC_PCH)

pith_add_module(pith_tool_api STATIC
  SOURCES
    src/tool_api/tool.cpp
  DEPS
    pith_base
  STD_PCH)

pith_add_module(pith_core STATIC
  SOURCES
  src/agent/event_json.cpp
  src/agent/loop.cpp
  src/agent/permission.cpp
  src/cli/args.cpp
  src/cli/auth.cpp
  src/cli/file_args.cpp
  src/cli/mcp_cli.cpp
  src/cli/migrate.cpp
  src/cli/oauth.cpp
  src/cli/paths.cpp
  src/cli/run.cpp
  src/cli/runtime.cpp
  src/cli/selftest.cpp
  src/cli/tool_filter.cpp
  src/context/cache_warmer.cpp
  src/context/compaction.cpp
  src/context/prompt.cpp
  src/context/resources.cpp
  src/context/settings.cpp
  src/context/tokens.cpp
  src/context/transcript.cpp
  src/extension/extension.cpp
  src/mcp/client.cpp
  src/provider/anthropic.cpp
  src/provider/azure.cpp
  src/provider/bedrock.cpp
  src/provider/google.cpp
  src/provider/http.cpp
  src/provider/models.cpp
  src/provider/openai.cpp
  src/provider/relay.cpp
  src/provider/responses.cpp
  src/provider/retry.cpp
  src/provider/types.cpp
  src/rpc/run.cpp
  src/rpc/server.cpp
  src/session/entry.cpp
  src/session/export_html.cpp
  src/session/store.cpp
  src/tool/bash.cpp
  src/tool/builtin.cpp
  src/tool/diff.cpp
  src/tool/edit.cpp
  src/tool/find.cpp
  src/tool/fs.cpp
  src/tool/glob.cpp
  src/tool/grep.cpp
  src/tool/ls.cpp
  src/tool/read.cpp
  src/tool/sandbox.cpp
  src/tool/tool_search.cpp
  src/tool/walk.cpp
  src/tool/write.cpp
  src/tui/app.cpp
  src/tui/clipboard.cpp
  src/tui/completion.cpp
  src/tui/search.cpp
  src/tui/external_editor.cpp
  src/tui/format.cpp
  src/tui/key_parser.cpp
  src/tui/keybindings.cpp
  src/tui/line_editor.cpp
  src/tui/markdown.cpp
  src/tui/run.cpp
  src/tui/terminal.cpp
  src/tui/terminal_image.cpp
  src/tui/theme.cpp
  DEPS
    pith_base
    pith_async
    pith_tool_api
    STDEXEC::stdexec
    CURL::libcurl
    nlohmann_json::nlohmann_json
    Threads::Threads
  STDEXEC_PCH
  STD_PCH)

# 兼容别名：旧脚本/测试仍引用 pi_core。
add_library(pi_core INTERFACE)
target_link_libraries(pi_core INTERFACE pith_core)

add_executable(pith src/main.cpp)
target_link_libraries(pith PRIVATE pith_core)

if(PICPP_STATIC_RUNTIME AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_options(pith PRIVATE -static-libstdc++ -static-libgcc)
endif()

# ---------------------------------------------------------------------------
# 安装/导出：为嵌入和后续插件 SDK 提供 find_package(pith)。
# 公共头暂按现有 src 布局安装；Phase 2 会收敛到 include/pith。
# ---------------------------------------------------------------------------
include(CMakePackageConfigHelpers)

install(TARGETS pith_base pith_tool_api
  EXPORT pithTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(TARGETS pith RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(DIRECTORY src/
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/pith
  FILES_MATCHING PATTERN "*.hpp")

install(EXPORT pithTargets
  NAMESPACE pith::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/pith)

configure_package_config_file(
  cmake/pithConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/pithConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/pith)

write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/pithConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion)

install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/pithConfig.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/pithConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/pith)

if(PICPP_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
