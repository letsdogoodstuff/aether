# RtScene and the reference path tracer. Each source file is one ctest entry, so that it holds the GPU briefly.
set(root ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
set(definitions
  AETHER_TEST_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
  AETHER_TEST_OUTPUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/output"
  AETHER_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  AETHER_SHADER_ROOT="${root}/shaders")

add_executable(reference_tests ../../support/main.cpp ../../rhi/gpu.cpp scenes.cpp rt_scene_test.cpp lights_test.cpp furnace_test.cpp transport_test.cpp)
target_include_directories(reference_tests PRIVATE ../../support ../../rhi)
target_compile_definitions(reference_tests PRIVATE ${definitions})
target_link_libraries(reference_tests PRIVATE aether_reference aether_rt_scene aether_shader aether_rhi aether_platform aether_doctest aether_warnings)

# Renders the scenes of benchmarks/, for comparison with other renderers.
add_executable(reference_render render_scene.cpp)
target_compile_definitions(reference_render PRIVATE AETHER_SHADER_ROOT="${root}/shaders")
target_link_libraries(reference_render PRIVATE aether_reference aether_rt_scene aether_assets aether_shader aether_rhi aether_platform aether_warnings)

set(shader_validation "MTL_DEBUG_LAYER=1;MTL_SHADER_VALIDATION=1;MTL_SHADER_VALIDATION_REPORT_TO_STDERR=1")
set(timed_case "no submission holds the GPU for long")
foreach(group rt_scene lights furnace transport)
  set(skip "")
  if(group STREQUAL transport)
    set(skip "--test-case-exclude=${timed_case}")
  endif()
  add_test(NAME reference.${group} COMMAND reference_tests --source-file=*/${group}_test.cpp ${skip})
  set_tests_properties(reference.${group} PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "MTL_DEBUG_LAYER=1")
endforeach()
# The one case that measures time has an entry of its own: tools/cleancheck.sh runs it with the GPU to itself, and the
# rest, which compares images, beside other tests.
add_test(NAME reference.submission COMMAND reference_tests --source-file=*/transport_test.cpp "--test-case=${timed_case}")
set_tests_properties(reference.submission PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "MTL_DEBUG_LAYER=1")
add_test(NAME reference.rt_scene.shader_validation COMMAND reference_tests --source-file=*/rt_scene_test.cpp)
set_tests_properties(reference.rt_scene.shader_validation PROPERTIES LABELS "gpu;shader-validation" RESOURCE_LOCK gpu
  ENVIRONMENT "${shader_validation}" FAIL_REGULAR_EXPRESSION "executing [a-z]+ function")
