# 统一的模块 target 创建。
#
# 目的：
#   1. 每个模块独立 target，依赖方向可检查；
#   2. 编译告警/PCH/包含路径集中配置，避免各 target 漂移；
#   3. 后续 install/export 只改这里。
#
# 用法：
#   pith_add_module(pith_base STATIC
#     SOURCES src/base/a.cpp src/base/b.cpp
#     DEPS nlohmann_json::nlohmann_json
#     STD_PCH)
#
# 选项：
#   STATIC / INTERFACE  库类型（默认 STATIC）
#   STDEXEC_PCH         预编译 <stdexec/execution.hpp> 等
#   STD_PCH             预编译常用标准库头

include_guard(GLOBAL)

function(pith_add_module name)
  cmake_parse_arguments(PITH_MODULE
    "STATIC;INTERFACE;STDEXEC_PCH;STD_PCH"
    ""
    "SOURCES;DEPS"
    ${ARGN})

  if(PITH_MODULE_INTERFACE)
    add_library(${name} INTERFACE)
  else()
    add_library(${name} STATIC ${PITH_MODULE_SOURCES})
  endif()

  # Phase 1 仍以 src 作为统一 include 根；Phase 2 会把公共头移到 include/pith。
  target_include_directories(${name} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/src>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/pith>)

  if(NOT PITH_MODULE_INTERFACE)
    if(MSVC)
      # /utf-8 是硬要求：源码里有中文字面量，缺省会按本地代码页（GBK）解释；
      # /Zc:__cplusplus 让 __cplusplus 反映真实标准，否则 cpp_features.hpp
      # 的特性探测全部失效。
      target_compile_options(${name} PRIVATE
        /W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc /bigobj)
      if(PICPP_WERROR)
        target_compile_options(${name} PRIVATE /WX)
      endif()
    else()
      target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
      if(PICPP_WERROR)
        target_compile_options(${name} PRIVATE -Werror)
      endif()
    endif()
  endif()

  if(PITH_MODULE_DEPS)
    target_link_libraries(${name} PUBLIC ${PITH_MODULE_DEPS})
  endif()

  if(PITH_MODULE_STDEXEC_PCH)
    target_precompile_headers(${name} PRIVATE
      <stdexec/execution.hpp>
      <exec/static_thread_pool.hpp>)
  endif()

  if(PITH_MODULE_STD_PCH)
    target_precompile_headers(${name} PRIVATE
      <string>
      <string_view>
      <vector>
      <optional>
      <functional>
      <future>
      <thread>
      <cstdint>)
  endif()
endfunction()
