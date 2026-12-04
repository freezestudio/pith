cmake_minimum_required(VERSION 3.28)

project(pith
  VERSION 0.1.16
  DESCRIPTION "C++ port of the pi agent harness"
  LANGUAGES CXX)

# README 声明 GCC 14+ / Clang 17+；C++26 构建依赖这些版本的库特性，
# 在配置阶段直接拒绝更低版本，避免在编译中途出现难以理解的错误。
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  if(CMAKE_CXX_COMPILER_VERSION VERSION_LESS 14)
    message(FATAL_ERROR
      "pith 需要 GCC 14+（当前 ${CMAKE_CXX_COMPILER_VERSION}）；"
      "请升级编译器或使用 -DCMAKE_CXX_COMPILER=<g++-14+>")
  endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  if(CMAKE_CXX_COMPILER_VERSION VERSION_LESS 17)
    message(FATAL_ERROR
      "pith 需要 Clang 17+（当前 ${CMAKE_CXX_COMPILER_VERSION}）")
  endif()
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
  # stdexec 的 CI 矩阵从 VS 2022 17.13（19.43）起验证 MSVC。
  if(CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19.43)
    message(FATAL_ERROR
      "pith 需要 MSVC 19.43+（VS 2022 17.13+；当前 ${CMAKE_CXX_COMPILER_VERSION}）")
  endif()
endif()

# ---- 标准：默认 C++26，可用 -DPICPP_STD=23 回退 ----
set(PICPP_STD "26" CACHE STRING "C++ 标准（26 或 23）")
# CMake 还没有 CXX26 的 MSVC 方言描述（CMAKE_CXX_STANDARD_LATEST 停在 23），
# 直接把 CXX_STANDARD 设为 26 会在 FindThreads 的 try_compile 阶段报
# “compiler does not support CXX26”。MSVC 的 C++23 选项本身就是
# /std:c++latest，恰好覆盖 26 的能力，因此这里按 23 描述、逻辑标准仍是 26。
if(MSVC AND PICPP_STD STREQUAL "26")
  set(CMAKE_CXX_STANDARD 23)
else()
  set(CMAKE_CXX_STANDARD ${PICPP_STD})
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# MSVC 没有独立的 C++23 档，26 由 /std:c++latest 承载；cxx_std_26 元特性
# 到 CMake 3.30 才完整实现，低版本在 MSVC 上行为不可靠。
if(MSVC AND PICPP_STD STREQUAL "26" AND CMAKE_VERSION VERSION_LESS 3.30)
  message(FATAL_ERROR "MSVC + C++26 需要 CMake 3.30+（当前 ${CMAKE_VERSION}）")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(PICPP_BUILD_TESTS "构建测试" ON)
option(PICPP_WERROR "警告视为错误" OFF)
option(PICPP_STATIC_RUNTIME "静态链接 libstdc++/libgcc（发布产物用）" OFF)
option(PICPP_BUILD_BENCH "构建性能基准" OFF)

# MSVC 全局编译选项：不止业务模块，测试与插件 DLL 也会读中文源码。
# /utf-8 缺失时 MSVC 按本地代码页（如 GBK）解析，中文注释可能吞掉后续
# 代码并报出莫名的 C2059；/Zc:__cplusplus 见 cmake/PithModule.cmake。
if(MSVC)
  add_compile_options(/utf-8 /permissive- /Zc:__cplusplus /EHsc /bigobj)
  # 代码里有大量 POSIX 风格的 strerror/strftime；MSVC 的 C4996 只针对 CRT
  # “更安全”建议，不代表真实缺陷。缓冲区长度已由调用点自己控制。
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()

if(WIN32)
  # windows.h 的 min/max 宏会破坏 std::min/std::max（libcurl 的 schannel
  # 头会间接拉入 windows.h）；WIN32_LEAN_AND_MEAN 去掉多余子系统头。
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# MSVC 的对应物是 /MT（MultiThreaded）；必须对全部 target 一致，否则
# 链接时报 LNK2038 RuntimeLibrary 不匹配。变量要在创建 target 之前设置。
if(MSVC AND PICPP_STATIC_RUNTIME)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

include(cmake/Dependencies.cmake)
include(cmake/PithModule.cmake)
include(GNUInstallDirs)

# 内置模型目录：data/models.json -> 生成的分片 C++ 字符串，避免运行时读文件。
# 目录由 scripts/gen_models.py 生成；数据变化时自动重新配置。
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/data/models.json")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/data/models.json" PITH_MODELS_JSON_TEXT)
string(LENGTH "${PITH_MODELS_JSON_TEXT}" PITH_MODELS_JSON_LENGTH)
set(PITH_MODELS_JSON_PARTS "")
set(_models_offset 0)
# MSVC 的单个字符串字面量上限是 65535 字节；JSON 转义后长度会膨胀，
# 60000 原始字符会触发 C2026。16000 留足余量，仍远在编译器上限内。
set(_models_chunk 16000)
while(_models_offset LESS PITH_MODELS_JSON_LENGTH)
  string(SUBSTRING "${PITH_MODELS_JSON_TEXT}" ${_models_offset} ${_models_chunk} _models_part)
  string(REPLACE "\\" "\\\\" _models_part "${_models_part}")
  string(REPLACE "\"" "\\\"" _models_part "${_models_part}")
  string(REPLACE "\n" "\\n" _models_part "${_models_part}")
  string(APPEND PITH_MODELS_JSON_PARTS "  \"${_models_part}\",\n")
  math(EXPR _models_offset "${_models_offset} + ${_models_chunk}")
endwhile()
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/models_builtin.hpp.in"
  "${CMAKE_CURRENT_BINARY_DIR}/generated/models_builtin.hpp"
  @ONLY)

# ---------------------------------------------------------------------------
# 模块化 target（Phase 2）
#
# 依赖方向（单向）：
#   base
#    ├── async
#    ├── protocol ── provider
#    ├── session
#    ├── tool_api ── tools
#    ├── context ── session, protocol
#    ├── agent ──── tool_api, context, protocol, session
#    ├── mcp ────── tool_api, protocol
#    ├── extension ─ tools, tool_api, protocol
#    ├── runtime ── 以上业务模块 + config/auth
#    ├── rpc ────── runtime, agent, context, protocol, session
#    ├── tui ────── runtime, agent, context, protocol, session, tool_api
#    └── cli ────── runtime, rpc, tui
#
# 规则由 scripts/check_boundaries.sh 检查。
# ---------------------------------------------------------------------------
pith_add_module(pith_base STATIC
  SOURCES
    src/base/aws_sign.cpp
    src/base/base64.cpp
    src/base/crypto.cpp
    src/base/ed25519.cpp
    src/base/glob.cpp
    src/base/image.cpp
    src/base/image_resize.cpp
    src/base/sha512.cpp
    src/base/sse.cpp
    src/base/utf8.cpp
  DEPS
    nlohmann_json::nlohmann_json
  STD_PCH)

# 版本宏随 pith_base 导出，find_package(pith) 的消费者也能拿到正确版本。
target_compile_definitions(pith_base PUBLIC PITH_VERSION="${PROJECT_VERSION}")

# 平台抽象层：Windows 移植时唯一允许出现系统 API 差异的模块。
# 只依赖 pith_base（Result/Error），被下列业务模块以 PUBLIC 依赖引入。
if(WIN32)
  # Winsock：OAuth 回环回调；POSIX 无需额外库。
  set(PITH_PLATFORM_SYSTEM_LIBS ws2_32 windowscodecs ole32 crypt32 userenv advapi32)
endif()

pith_add_module(pith_platform STATIC
  SOURCES
    src/platform/appcontainer.cpp
    src/platform/child_process.cpp
    src/platform/clipboard.cpp
    src/platform/dpapi.cpp
    src/platform/dynlib.cpp
    src/platform/fsutil.cpp
    src/platform/input.cpp
    src/platform/net.cpp
    src/platform/process.cpp
    src/platform/release.cpp
    src/platform/sandbox.cpp
    src/platform/terminal.cpp
  DEPS
    pith_base
  STD_PCH)

if(PITH_PLATFORM_SYSTEM_LIBS)
  target_link_libraries(pith_platform PUBLIC ${PITH_PLATFORM_SYSTEM_LIBS})
endif()

# 图片缩放（inputLimits.images.resize）：libpng + libjpeg 可选。
# 缺失时 resize_image 返回 nullopt，构建与运行不受影响。
find_package(PNG QUIET)
find_package(JPEG QUIET)
if(PNG_FOUND AND JPEG_FOUND)
  set(PITH_WITH_IMAGE_CODECS ON)
  target_link_libraries(pith_base PUBLIC PNG::PNG JPEG::JPEG)
  target_compile_definitions(pith_base PUBLIC PITH_HAS_IMAGE_CODECS=1)
  message(STATUS "图片缩放: 启用（libpng ${PNG_VERSION_STRING}, libjpeg）")
else()
  set(PITH_WITH_IMAGE_CODECS OFF)
  target_compile_definitions(pith_base PUBLIC PITH_HAS_IMAGE_CODECS=0)
  message(STATUS "图片缩放: 未启用（需要 libpng 与 libjpeg 开发包）")
endif()

pith_add_module(pith_async STATIC
  SOURCES
    src/async/runtime.cpp
  DEPS
    STDEXEC::stdexec
    Threads::Threads
  STDEXEC_PCH)

pith_add_module(pith_session STATIC
  SOURCES
    src/session/entry.cpp
    src/session/export_html.cpp
    src/session/store.cpp
  DEPS
    nlohmann_json::nlohmann_json
  STD_PCH)

pith_add_module(pith_config STATIC
  SOURCES
    src/config/file_args.cpp
    src/config/paths.cpp
    src/config/tool_filter.cpp
  DEPS
    pith_platform
    pith_base
    pith_session
  STD_PCH)

pith_add_module(pith_protocol STATIC
  SOURCES
    src/provider/types.cpp
    src/provider/http.cpp
    src/provider/retry.cpp
  DEPS
    pith_base
    CURL::libcurl
    Threads::Threads
  STD_PCH)

pith_add_module(pith_auth STATIC
  SOURCES
    src/auth/auth.cpp
    src/auth/callback_server.cpp
    src/auth/oauth.cpp
    src/auth/pkce.cpp
  DEPS
    pith_platform
    pith_base
    pith_config
    pith_protocol
    pith_provider
  STD_PCH)

pith_add_module(pith_provider STATIC
  SOURCES
    src/provider/anthropic.cpp
    src/provider/azure.cpp
    src/provider/bedrock.cpp
    src/provider/factory.cpp
    src/provider/google.cpp
    src/provider/models.cpp
    src/provider/openai.cpp
    src/provider/relay.cpp
    src/provider/request_json.cpp
    src/provider/responses.cpp
    src/provider/stream_event_batcher.cpp
    src/provider/stream_event_json.cpp
  DEPS
    pith_base
    pith_platform
    pith_protocol
  STD_PCH)
target_include_directories(pith_provider PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}/generated")

pith_add_module(pith_tool_api STATIC
  SOURCES
    src/tool_api/tool.cpp
  DEPS
    pith_base
  STD_PCH)

pith_add_module(pith_plugin STATIC
  SOURCES
    src/plugin/host.cpp
    src/plugin/manifest.cpp
    src/plugin/native.cpp
    src/plugin/signature.cpp
    src/plugin/status.cpp
  DEPS
    pith_platform
    pith_base
    pith_tool_api
    pith_tools
    ${CMAKE_DL_LIBS}
  STD_PCH)
target_include_directories(pith_plugin PUBLIC
  $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>)

pith_add_module(pith_tools STATIC
  SOURCES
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
  DEPS
    pith_platform
    pith_base
    pith_tool_api
  STD_PCH)

pith_add_module(pith_context STATIC
  SOURCES
    src/context/cache_warmer.cpp
    src/context/compaction.cpp
    src/context/prompt.cpp
    src/context/resources.cpp
    src/context/settings.cpp
    src/context/tokens.cpp
    src/context/transcript.cpp
  DEPS
    pith_platform
    pith_base
    pith_config
    pith_protocol
    pith_session
  STD_PCH)

pith_add_module(pith_agent STATIC
  SOURCES
    src/agent/event_json.cpp
    src/agent/loop.cpp
    src/agent/permission.cpp
    src/agent/queue.cpp
    src/agent/tool_runtime.cpp
  DEPS
    pith_base
    pith_context
    pith_protocol
    pith_session
    pith_tool_api
  STD_PCH)

pith_add_module(pith_mcp STATIC
  SOURCES
    src/mcp/client.cpp
  DEPS
    pith_platform
    pith_base
    pith_protocol
    pith_tool_api
  STD_PCH)

pith_add_module(pith_extension STATIC
  SOURCES
    src/extension/extension.cpp
  DEPS
    pith_base
    pith_platform
    pith_protocol
    pith_tool_api
    pith_tools
  STD_PCH)

pith_add_module(pith_runtime STATIC
  SOURCES
    src/runtime/runtime.cpp
  DEPS
    pith_agent
    pith_auth
    pith_base
    pith_config
    pith_context
    pith_extension
    pith_mcp
    pith_plugin
    pith_protocol
    pith_provider
    pith_session
    pith_tools
  STD_PCH)

pith_add_module(pith_rpc STATIC
  SOURCES
    src/rpc/run.cpp
    src/rpc/server.cpp
  DEPS
    pith_agent
    pith_base
    pith_config
    pith_context
    pith_protocol
    pith_runtime
    pith_session
  STD_PCH)

pith_add_module(pith_tui STATIC
  SOURCES
    src/tui/app_helpers.cpp
    src/tui/app_signals.cpp
    src/tui/cache_notice.cpp
    src/tui/pickers.cpp
    src/tui/plugin_ui.cpp
    src/tui/resume_command.cpp
    src/tui/transcript_model.cpp
    src/tui/tool_view.cpp
    src/tui/clipboard.cpp
    src/tui/completion.cpp
    src/tui/external_editor.cpp
    src/tui/format.cpp
    src/tui/keybindings.cpp
    src/tui/key_parser.cpp
    src/tui/line_editor.cpp
    src/tui/markdown.cpp
    src/tui/search.cpp
    src/tui/terminal_image.cpp
    src/tui/terminal_protocol.cpp
    src/tui/theme.cpp
  DEPS
    pith_platform
    pith_base
    pith_context
    pith_protocol
    pith_session
  STD_PCH)

pith_add_module(pith_frontend_tui STATIC
  SOURCES
    src/frontend/tui/app.cpp
    src/frontend/tui/app_commands.cpp
    src/frontend/tui/app_render_event.cpp
    src/frontend/tui/app_run.cpp
    src/frontend/tui/app_submit.cpp
    src/frontend/tui/app_view.cpp
    src/frontend/tui/app_keys.cpp
    src/frontend/tui/app_mouse.cpp
    src/frontend/tui/app_pickers.cpp
    src/frontend/tui/app_plugin_ui.cpp
    src/frontend/tui/plugin_panel.cpp
    src/frontend/tui/run.cpp
  DEPS
    pith_platform
    pith_agent
    pith_auth
    pith_base
    pith_config
    pith_context
    pith_plugin
    pith_protocol
    pith_runtime
    pith_session
    pith_tool_api
    pith_tui
  STD_PCH)

# --version 使用 CMake 项目版本，避免多处手写。
add_compile_definitions(PITH_VERSION="${PROJECT_VERSION}")

pith_add_module(pith_cli STATIC
  SOURCES
    src/cli/args.cpp
    src/cli/doctor_cli.cpp
    src/cli/mcp_cli.cpp
    src/cli/migrate.cpp
    src/cli/plugin_cli.cpp
    src/cli/run.cpp
    src/cli/sandbox_cli.cpp
    src/cli/selftest.cpp
    src/cli/sign_cli.cpp
    src/cli/update_cli.cpp
  DEPS
    pith_platform
    pith_agent
    pith_async
    pith_auth
    pith_base
    pith_config
    pith_context
    pith_mcp
    pith_plugin
    pith_protocol
    pith_provider
    pith_rpc
    pith_frontend_tui
    pith_runtime
    pith_session
    pith_tui
  STDEXEC_PCH
  STD_PCH)

# 业务模块聚合（不含前端）。
add_library(pith_core INTERFACE)
target_link_libraries(pith_core INTERFACE
  pith_platform
  pith_agent
  pith_async
  pith_auth
  pith_base
  pith_config
  pith_context
  pith_extension
  pith_mcp
  pith_protocol
  pith_provider
  pith_runtime
  pith_session
  pith_tool_api
  pith_tools)

# 兼容别名：旧脚本/测试仍引用 pi_core（含前端，便于现有测试）。
add_library(pi_core INTERFACE)
target_link_libraries(pi_core INTERFACE pith_core pith_cli pith_frontend_tui pith_rpc pith_tui)

add_executable(pith src/main.cpp)
target_link_libraries(pith PRIVATE pith_cli)

if(PICPP_STATIC_RUNTIME AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_options(pith PRIVATE -static-libstdc++ -static-libgcc)
endif()

# ---------------------------------------------------------------------------
# 安装/导出：为嵌入和后续插件 SDK 提供 find_package(pith)。
# 只安装四个导出 target 的公共头；provider/agent/tui 等私有模块不进入安装面。
# ---------------------------------------------------------------------------
include(CMakePackageConfigHelpers)

install(TARGETS pith_base pith_platform pith_plugin pith_tool_api pith_tools
  EXPORT pithTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(TARGETS pith RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# 与 install(TARGETS ... EXPORT pithTargets) 保持一致：只安装
# base / platform / tool_api / tool / plugin 的公共头。
install(DIRECTORY src/base src/platform src/tool_api src/tool src/plugin
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/pith
  FILES_MATCHING PATTERN "*.hpp")

install(DIRECTORY include/pith/
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/pith
  FILES_MATCHING PATTERN "*.h")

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

if(PICPP_BUILD_BENCH)
  add_subdirectory(bench)
endif()
