# GPU tests of the realtime GI building blocks. Each source file is one ctest entry so that it holds the GPU briefly.
set(gpu_helper "${CMAKE_CURRENT_SOURCE_DIR}/../../rhi")
if(DEFINED AETHER_RHI_DIR)
  set(gpu_helper "${AETHER_RHI_DIR}/../../tests/rhi")  # the one that belongs to that copy
endif()
add_executable(realtime_tests ../../support/main.cpp ${gpu_helper}/gpu.cpp blocks_test.cpp cache_test.cpp moves_test.cpp placement_test.cpp transport_test.cpp lookup_test.cpp truth_test.cpp slip_test.cpp leak_test.cpp unrest_test.cpp
  lab/runner.cpp ../reference/scenes.cpp)
target_include_directories(realtime_tests PRIVATE ../../support ${gpu_helper} ${PROJECT_SOURCE_DIR}/engine/radiance/realtime/src)
target_compile_definitions(realtime_tests PRIVATE
  AETHER_TEST_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
  AETHER_TEST_OUTPUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/output"
  AETHER_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  AETHER_GI_SHADER_DIR="${PROJECT_SOURCE_DIR}/shaders/radiance/realtime"
  AETHER_SHADER_ROOT="${PROJECT_SOURCE_DIR}/shaders"
  AETHER_LAB_SHADER="${CMAKE_CURRENT_SOURCE_DIR}/shaders/lab.slang")
target_link_libraries(realtime_tests PRIVATE aether_realtime_gi aether_reference aether_rt_scene aether_shader aether_rhi aether_platform aether_doctest aether_warnings)

set(shader_validation "MTL_DEBUG_LAYER=1;MTL_SHADER_VALIDATION=1;MTL_SHADER_VALIDATION_REPORT_TO_STDERR=1")
add_test(NAME realtime.unrest COMMAND realtime_tests --source-file=*unrest_test.cpp)
add_test(NAME realtime.moves COMMAND realtime_tests --source-file=*moves_test.cpp)
foreach(group blocks cache placement transport lookup)
  add_test(NAME realtime.${group} COMMAND realtime_tests --source-file=*${group}_test.cpp)
  set_tests_properties(realtime.${group} PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "MTL_DEBUG_LAYER=1")
  add_test(NAME realtime.${group}.shader_validation COMMAND realtime_tests --source-file=*${group}_test.cpp)
  set_tests_properties(realtime.${group}.shader_validation PROPERTIES LABELS "gpu;shader-validation" RESOURCE_LOCK gpu
    ENVIRONMENT "${shader_validation}" FAIL_REGULAR_EXPRESSION "executing [a-z]+ function")
endforeach()

# Minutes under shader validation, which the groups above already give the same passes.
foreach(group truth leak slip)
  add_test(NAME realtime.${group} COMMAND realtime_tests --source-file=*${group}_test.cpp)
  set_tests_properties(realtime.${group} PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "MTL_DEBUG_LAYER=1")
endforeach()

# Runs the GI on the scenes of benchmarks/, with images, timings and a comparison with the reference path tracer.
add_executable(gi_lab lab/lab.cpp lab/runner.cpp lab/benchmark_scene.cpp)
target_compile_definitions(gi_lab PRIVATE
  AETHER_SHADER_ROOT="${PROJECT_SOURCE_DIR}/shaders"
  AETHER_LAB_SHADER="${CMAKE_CURRENT_SOURCE_DIR}/shaders/lab.slang"
  AETHER_LAB_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(gi_lab PRIVATE aether_realtime_gi aether_reference aether_rt_scene aether_shader aether_rhi aether_platform aether_core aether_warnings)
