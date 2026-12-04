add_executable(test_base test_base.cpp)
target_link_libraries(test_base PRIVATE pith_base pith_platform)
add_test(NAME base COMMAND test_base)

add_executable(test_crypto test_crypto.cpp)
target_link_libraries(test_crypto PRIVATE pith_base)
add_test(NAME crypto COMMAND test_crypto)

add_executable(test_sse test_sse.cpp)
target_link_libraries(test_sse PRIVATE pith_base)
add_test(NAME sse COMMAND test_sse)

add_executable(test_utf8 test_utf8.cpp)
target_link_libraries(test_utf8 PRIVATE pith_base)
add_test(NAME utf8 COMMAND test_utf8)

add_executable(test_platform test_platform.cpp)
target_link_libraries(test_platform PRIVATE pith_platform)
add_test(NAME platform COMMAND test_platform)

add_executable(test_session test_session.cpp)
target_link_libraries(test_session PRIVATE pi_core)
add_test(NAME session COMMAND test_session)

add_executable(test_provider test_provider.cpp)
target_link_libraries(test_provider PRIVATE pi_core)
add_test(NAME provider COMMAND test_provider)

add_executable(test_agent test_agent.cpp)
target_link_libraries(test_agent PRIVATE pi_core)
add_test(NAME agent COMMAND test_agent)

add_executable(test_tool test_tool.cpp)
target_link_libraries(test_tool PRIVATE pi_core)
add_test(NAME tool COMMAND test_tool)

add_executable(test_cli test_cli.cpp)
target_link_libraries(test_cli PRIVATE pi_core)
add_test(NAME cli COMMAND test_cli)

add_executable(test_rpc test_rpc.cpp)
target_link_libraries(test_rpc PRIVATE pi_core)
add_test(NAME rpc COMMAND test_rpc)

add_executable(test_golden test_golden.cpp)
target_link_libraries(test_golden PRIVATE pi_core)
target_compile_definitions(test_golden PRIVATE PITH_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")
add_test(NAME golden COMMAND test_golden)

add_executable(test_tui test_tui.cpp)
target_link_libraries(test_tui PRIVATE pi_core)
add_test(NAME tui COMMAND test_tui)

add_executable(test_context test_context.cpp)
target_link_libraries(test_context PRIVATE pi_core)
add_test(NAME context COMMAND test_context)

add_executable(test_compaction test_compaction.cpp)
target_link_libraries(test_compaction PRIVATE pi_core)
add_test(NAME compaction COMMAND test_compaction)

add_executable(test_cache_warmer test_cache_warmer.cpp)
target_link_libraries(test_cache_warmer PRIVATE pi_core)
add_test(NAME cache_warmer COMMAND test_cache_warmer)

add_executable(test_models test_models.cpp)
target_link_libraries(test_models PRIVATE pi_core)
add_test(NAME models COMMAND test_models)

add_executable(test_image test_image.cpp)
target_link_libraries(test_image PRIVATE pi_core)
add_test(NAME image COMMAND test_image)

add_executable(test_resources test_resources.cpp)
target_link_libraries(test_resources PRIVATE pi_core)
add_test(NAME resources COMMAND test_resources)

add_executable(fake_mcp_server fake_mcp_server.cpp)
target_link_libraries(fake_mcp_server PRIVATE pi_core)

add_executable(test_aws test_aws.cpp)
target_link_libraries(test_aws PRIVATE pith_core)
add_test(NAME aws COMMAND test_aws)

add_executable(test_mcp test_mcp.cpp)
target_link_libraries(test_mcp PRIVATE pi_core)
target_compile_definitions(test_mcp PRIVATE FAKE_MCP_SERVER="$<TARGET_FILE:fake_mcp_server>")
add_dependencies(test_mcp fake_mcp_server)
add_test(NAME mcp COMMAND test_mcp)

add_executable(test_extension test_extension.cpp)
target_link_libraries(test_extension PRIVATE pi_core)
add_test(NAME extension COMMAND test_extension)

add_executable(test_auth test_auth.cpp)
target_link_libraries(test_auth PRIVATE pi_core)
add_test(NAME auth COMMAND test_auth)

add_executable(test_oauth test_oauth.cpp)
target_link_libraries(test_oauth PRIVATE pi_core)
add_test(NAME oauth COMMAND test_oauth)

add_executable(test_mcp_cli test_mcp_cli.cpp)
target_link_libraries(test_mcp_cli PRIVATE pi_core)
add_test(NAME mcp_cli COMMAND test_mcp_cli)

add_executable(test_plugin test_plugin.cpp)
target_link_libraries(test_plugin PRIVATE pith_plugin)
add_test(NAME plugin COMMAND test_plugin)

add_executable(fake_plugin fake_plugin.cpp)
target_link_libraries(fake_plugin PRIVATE pith_base)

add_executable(test_plugin_host test_plugin_host.cpp)
target_link_libraries(test_plugin_host PRIVATE pith_runtime)
target_compile_definitions(test_plugin_host PRIVATE FAKE_PLUGIN_PATH="$<TARGET_FILE:fake_plugin>")
add_dependencies(test_plugin_host fake_plugin)
add_test(NAME plugin_host COMMAND test_plugin_host)

add_executable(test_plugin_signature test_plugin_signature.cpp)
target_link_libraries(test_plugin_signature PRIVATE pith_plugin)
add_test(NAME plugin_signature COMMAND test_plugin_signature)

add_executable(test_plugin_cli test_plugin_cli.cpp)
target_link_libraries(test_plugin_cli PRIVATE pith_cli)
add_test(NAME plugin_cli COMMAND test_plugin_cli)

add_library(fake_native_plugin MODULE fake_native_plugin.cpp)
target_include_directories(fake_native_plugin PRIVATE ${CMAKE_SOURCE_DIR}/include ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(fake_native_plugin PRIVATE nlohmann_json::nlohmann_json)
set_target_properties(fake_native_plugin PROPERTIES PREFIX "")

add_executable(test_plugin_native test_plugin_native.cpp)
target_link_libraries(test_plugin_native PRIVATE pith_plugin)
target_compile_definitions(test_plugin_native PRIVATE
  NATIVE_PLUGIN_PATH="$<TARGET_FILE:fake_native_plugin>")
add_dependencies(test_plugin_native fake_native_plugin)
add_test(NAME plugin_native COMMAND test_plugin_native)
