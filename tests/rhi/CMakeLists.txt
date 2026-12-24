# GPU tests, split by source file so each holds the shared lock briefly. Every group runs with the API validation;
# the label "shader-validation" selects a second pass that adds GPU-side checks.
set(groups conformance resources sync raytracing images bc chain misuse ready lost window)
set(system layer_win32.cpp barrier_rules_win32.cpp)
if(APPLE)
  set(system layer.mm metalfx.mm)
endif()
list(TRANSFORM groups APPEND _test.cpp OUTPUT_VARIABLE sources)
add_executable(rhi_tests ../support/main.cpp gpu.cpp ${system} ${sources})
target_include_directories(rhi_tests PRIVATE ../support)
target_compile_options(rhi_tests PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
target_compile_definitions(rhi_tests PRIVATE
  AETHER_TEST_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
  AETHER_TEST_OUTPUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/output"
  AETHER_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
# aether_bc7enc (pinned by engine/assets) has the CPU decoders.
target_link_libraries(rhi_tests PRIVATE aether_shader aether_shader_pipelines aether_rhi_testing aether_rhi aether_platform aether_bc7enc aether_doctest aether_test_system aether_warnings)
if(APPLE)
  target_link_libraries(rhi_tests PRIVATE "-framework AppKit" "-framework Metal" "-framework MetalFX" "-framework QuartzCore")
endif()

# Shader validation only logs what it finds and fills in zeros, so the log decides.
foreach(group IN LISTS groups)
  add_test(NAME rhi.${group} COMMAND rhi_tests --source-file=*${group}_test.cpp)
  set_tests_properties(rhi.${group} PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")
  if(NOT APPLE)  # the layer goes on after an error
    set_tests_properties(rhi.${group} PROPERTIES FAIL_REGULAR_EXPRESSION "${gpu_errors}")
  endif()
  add_test(NAME rhi.${group}.shader_validation COMMAND rhi_tests --source-file=*${group}_test.cpp)
  set_tests_properties(rhi.${group}.shader_validation PROPERTIES LABELS "gpu;shader-validation" RESOURCE_LOCK gpu
    ENVIRONMENT "${gpu_validation}" FAIL_REGULAR_EXPRESSION "${gpu_errors}")
endforeach()
# The pass above is only worth something if it can fail: this one writes outside a buffer.
add_test(NAME rhi.shader_validation_catches_errors COMMAND rhi_tests --no-skip "--test-case=deliberate out-of-bounds write")
set_tests_properties(rhi.shader_validation_catches_errors PROPERTIES LABELS "gpu;shader-validation" RESOURCE_LOCK gpu
  ENVIRONMENT "${gpu_validation}" PASS_REGULAR_EXPRESSION "${gpu_errors}")

# The chain that races without barriers does not with one after every command.
add_test(NAME rhi.full_barriers COMMAND rhi_tests "--test-case=control: the same chain without barriers races")
set_tests_properties(rhi.full_barriers PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "MTL_DEBUG_LAYER=1;AETHER_FULL_BARRIERS=1")

if(NOT APPLE)  # without the layer, which reports what this tries
  add_test(NAME rhi.barrier_rules COMMAND rhi_tests --no-skip "--test-case=which barriers D3D12 refuses")
  set_tests_properties(rhi.barrier_rules PROPERTIES LABELS gpu RESOURCE_LOCK gpu)
  add_test(NAME rhi.storage_formats COMMAND rhi_tests "--test-case=storage formats")
  set_tests_properties(rhi.storage_formats PROPERTIES LABELS gpu RESOURCE_LOCK gpu)
endif()

# Costs quoted in docs/architecture/rhi.md. Run by hand in a release build, without validation.
add_executable(rhi_bench bench.cpp gpu.cpp ../support/main.cpp)
target_include_directories(rhi_bench PRIVATE ../support)
target_compile_definitions(rhi_bench PRIVATE
  AETHER_TEST_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
  AETHER_TEST_OUTPUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/output"
  AETHER_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(rhi_bench PRIVATE aether_shader aether_rhi aether_platform aether_doctest aether_warnings)

# The same for skinned figures; reads AETHER_FIGURE.
add_executable(figures_bench figures_bench.cpp gpu.cpp ../support/main.cpp)
target_include_directories(figures_bench PRIVATE ../support)
target_compile_definitions(figures_bench PRIVATE
  AETHER_TEST_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
  AETHER_TEST_OUTPUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/output"
  AETHER_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(figures_bench PRIVATE aether_shader aether_rhi aether_platform aether_doctest aether_warnings)
