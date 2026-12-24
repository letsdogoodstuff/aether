# Not part of the default build: cmake --build --preset release --target reference_view
add_executable(reference_view reference_view.cpp)
target_compile_definitions(reference_view PRIVATE AETHER_SHADER_DIR="${AETHER_SHADER_DIR}"
  AETHER_PATH_TRACE="${PROJECT_BINARY_DIR}/tests/render/path_trace.shader")
target_link_libraries(reference_view PRIVATE aether_nexus aether_render aether_reference aether_rt_scene aether_shader_package aether_platform aether_warnings)
add_dependencies(reference_view render_test_shaders)
