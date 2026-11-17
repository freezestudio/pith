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

add_library(pi_core STATIC
  src/agent/event_json.cpp
  src/agent/loop.cpp
  src/agent/permission.cpp
  src/agent/tool.cpp
  src/async/runtime.cpp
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
  src/util/aws_sign.cpp
  src/util/crypto.cpp
  src/util/glob.cpp
  src/util/image.cpp
  src/util/sse.cpp
  src/util/utf8.cpp)

target_include_directories(pi_core PUBLIC src)

target_link_libraries(pi_core
  PUBLIC
    STDEXEC::stdexec
    CURL::libcurl
    nlohmann_json::nlohmann_json
    Threads::Threads)

target_compile_options(pi_core PRIVATE
  -Wall -Wextra -Wpedantic -Wshadow)

if(PICPP_WERROR)
  target_compile_options(pi_core PRIVATE -Werror)
endif()

# stdexec 模板实例化很重，必须用 PCH 摊薄（实测可省 60%+ 编译时间）
target_precompile_headers(pi_core PRIVATE
  <stdexec/execution.hpp>
  <exec/static_thread_pool.hpp>
  <string>
  <string_view>
  <vector>
  <optional>
  <functional>
  <future>
  <thread>
  <cstdint>)

add_executable(pith src/main.cpp)
target_link_libraries(pith PRIVATE pi_core)

if(PICPP_STATIC_RUNTIME AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_options(pith PRIVATE -static-libstdc++ -static-libgcc)
endif()

if(PICPP_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
