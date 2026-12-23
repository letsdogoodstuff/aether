# Realtime reflections: tests, and a lab that runs them on the scenes of benchmarks/.
set(root ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
if(NOT DEFINED AETHER_GI_SHADER_DIR)
  set(AETHER_GI_SHADER_DIR ${root}/shaders/radiance/realtime)
endif()
# Each source file is one ctest entry so that it holds the GPU briefly.
add_executable(reflections_tests ../../support/main.cpp ../../rhi/gpu.cpp ../reference/scenes.cpp ../realtime/lab/runner.cpp energy_test.cpp image_test.cpp change_test.cpp leak_test.cpp light_test.cpp)
target_include_directories(reflections_tests PRIVATE ../../support ../../rhi)
target_compile_definitions(reflections_tests PRIVATE
  AETHER_TEST_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
  AETHER_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/output"
  AETHER_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  AETHER_SHADER_ROOT="${root}/shaders"
  AETHER_GI_SHADER_DIR="${AETHER_GI_SHADER_DIR}"
  AETHER_LAB_SHADER="${CMAKE_CURRENT_SOURCE_DIR}/shaders/lab.slang")
target_link_libraries(reflections_tests PRIVATE aether_reflections aether_realtime_gi aether_reference aether_rt_scene aether_shader aether_rhi aether_platform aether_doctest aether_warnings)
foreach(group energy image change leak light)
  add_test(NAME reflections.${group} COMMAND reflections_tests --source-file=*/${group}_test.cpp)
  set_tests_properties(reflections.${group} PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "MTL_DEBUG_LAYER=1")
endforeach()
add_test(NAME reflections.energy.shader_validation COMMAND reflections_tests --source-file=*/energy_test.cpp)
set_tests_properties(reflections.energy.shader_validation PROPERTIES LABELS "gpu;shader-validation" RESOURCE_LOCK gpu
  ENVIRONMENT "MTL_DEBUG_LAYER=1;MTL_SHADER_VALIDATION=1;MTL_SHADER_VALIDATION_REPORT_TO_STDERR=1" FAIL_REGULAR_EXPRESSION "executing [a-z]+ function")

# Runs reflections on the scenes of benchmarks/. The scene loader is the one of the GI lab.
add_executable(refl_lab lab/lab.cpp ../realtime/lab/benchmark_scene.cpp)
target_include_directories(refl_lab PRIVATE ../realtime/lab)
target_compile_definitions(refl_lab PRIVATE
  AETHER_SHADER_ROOT="${root}/shaders"
  AETHER_GI_SHADER_DIR="${AETHER_GI_SHADER_DIR}"
  AETHER_LAB_SHADER="${CMAKE_CURRENT_SOURCE_DIR}/shaders/lab.slang"
  AETHER_LAB_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(refl_lab PRIVATE aether_reflections aether_realtime_gi aether_reference aether_rt_scene aether_shader aether_rhi aether_platform aether_core aether_warnings)
