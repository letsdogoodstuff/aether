add_executable(shader_tests ../support/main.cpp compiler_test.cpp)
target_include_directories(shader_tests PRIVATE ../support)
target_compile_definitions(shader_tests PRIVATE AETHER_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}" AETHER_SHADERC="$<TARGET_FILE:aether_shaderc>")
add_dependencies(shader_tests aether_shaderc)
target_link_libraries(shader_tests PRIVATE aether_shader aether_doctest aether_warnings)
add_test(NAME shader.compiler COMMAND shader_tests)

# For Vulkan and D3D12, which nothing here can run.
add_executable(shader_portable_tests ../support/main.cpp portable_test.cpp)
target_compile_definitions(shader_portable_tests PRIVATE AETHER_SOURCE_DIR="${PROJECT_SOURCE_DIR}" AETHER_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(shader_portable_tests PRIVATE slang::slang aether_doctest aether_warnings)
add_test(NAME shader.portable COMMAND shader_portable_tests)

# The C++ side of every parameter block against the compiled shaders. No GPU. render_test_shaders is made later, in tests/render, which is for macOS only.
if(APPLE)
  add_executable(shader_blocks_tests ../support/main.cpp blocks_test.cpp)
  target_include_directories(shader_blocks_tests PRIVATE ../support)
  target_compile_definitions(shader_blocks_tests PRIVATE
    AETHER_PACKAGES="$<JOIN:$<TARGET_PROPERTY:aether_render_shaders,AETHER_PACKAGES>,|>|$<JOIN:$<TARGET_PROPERTY:render_test_shaders,AETHER_PACKAGES>,|>")
  target_link_libraries(shader_blocks_tests PRIVATE aether_realtime_gi aether_reflections aether_render aether_rt_scene aether_shader_package aether_rhi aether_doctest aether_warnings)
  add_dependencies(shader_blocks_tests aether_render_shaders render_test_shaders)
  add_test(NAME shader.blocks COMMAND shader_blocks_tests)
endif()

add_executable(shader_reload_tests ../support/main.cpp ../rhi/gpu.cpp reload_test.cpp)
target_include_directories(shader_reload_tests PRIVATE ../support)
target_compile_definitions(shader_reload_tests PRIVATE
  AETHER_TEST_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
  AETHER_TEST_OUTPUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../rhi/output"
  AETHER_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(shader_reload_tests PRIVATE aether_shader aether_rhi aether_platform aether_doctest aether_warnings)
add_test(NAME shader.reload COMMAND shader_reload_tests)

# Links only what the Player links.
aether_add_shaders(player_test_shaders OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/packages SOURCES shaders/player.slang)
add_executable(shader_player_tests ../support/main.cpp player_test.cpp)
target_include_directories(shader_player_tests PRIVATE ../support)
target_compile_definitions(shader_player_tests PRIVATE AETHER_TEST_PACKAGE="${CMAKE_CURRENT_BINARY_DIR}/packages/player.shader")
target_link_libraries(shader_player_tests PRIVATE aether_shader_package aether_rhi aether_doctest aether_warnings)
add_dependencies(shader_player_tests player_test_shaders)
add_test(NAME shader.player COMMAND shader_player_tests)
if(APPLE)
  add_test(NAME shader.player_links_no_slang COMMAND otool -L $<TARGET_FILE:shader_player_tests>)
  set_tests_properties(shader.player_links_no_slang PROPERTIES PASS_REGULAR_EXPRESSION "Metal.framework" FAIL_REGULAR_EXPRESSION "slang\\.|slang-")
endif()

set_tests_properties(shader.reload shader.player PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")
