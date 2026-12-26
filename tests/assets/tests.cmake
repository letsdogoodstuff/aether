# Included from tests/CMakeLists.txt, so paths are relative to tests/.
function(assets_test name)
  aether_test(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE aether_assets aether_stb)
  target_compile_definitions(${name} PRIVATE AETHER_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
endfunction()

assets_test(assets_import_tests assets/import_test.cpp)
target_include_directories(assets_import_tests PRIVATE ${PROJECT_SOURCE_DIR}/engine/assets/src)  # to count in watch.h
assets_test(assets_untrusted_tests assets/untrusted_test.cpp)
assets_test(assets_database_tests assets/database_test.cpp)
assets_test(assets_command_tests assets/commands_test.cpp)
target_link_libraries(assets_command_tests PRIVATE aether_nexus)
assets_test(assets_memory_tests assets/memory_test.cpp)
# A short mutation run; longer: AETHER_FUZZ_SECONDS=60 ./assets_fuzz_tests
assets_test(assets_fuzz_tests assets/fuzz_test.cpp)
target_include_directories(assets_fuzz_tests PRIVATE ${PROJECT_SOURCE_DIR}/engine/assets/src)
# Official Khronos models from .cache (tests/assets/fetch_samples.sh); skipped when they are absent.
add_executable(assets_samples_tests assets/samples_test.cpp support/main.cpp)
target_include_directories(assets_samples_tests PRIVATE support)
target_link_libraries(assets_samples_tests PRIVATE aether_assets aether_scene aether_platform aether_stb
  aether_doctest aether_test_system aether_warnings)
target_compile_definitions(assets_samples_tests PRIVATE AETHER_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
foreach(part small medium flight tangents)
  add_test(NAME assets_samples_${part} COMMAND assets_samples_tests "--test-case=samples ${part}*")
endforeach()
# No test may hang a run: TSan takes about a minute for the slowest one.
set_tests_properties(assets_import_tests assets_untrusted_tests assets_database_tests assets_fuzz_tests
  assets_command_tests assets_memory_tests assets_samples_small assets_samples_medium assets_samples_flight assets_samples_tangents
  PROPERTIES TIMEOUT 300)
# Built everywhere so it cannot rot; run by hand on a release build.
add_executable(assets_bench assets/assets_bench.cpp)
target_link_libraries(assets_bench PRIVATE aether_assets aether_platform aether_warnings)
target_compile_definitions(assets_bench PRIVATE AETHER_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

# The GPU side; these share the GPU with the other suites.
if(TARGET aether_asset_gpu)
  assets_test(assets_gpu_tests assets/gpu_test.cpp)
  target_link_libraries(assets_gpu_tests PRIVATE aether_asset_gpu aether_asset_mesh_source aether_shader)
  target_compile_definitions(assets_gpu_tests PRIVATE AETHER_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
  set_tests_properties(assets_gpu_tests PROPERTIES TIMEOUT 300 LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")
  add_executable(assets_gpu_bench assets/gpu_bench.cpp)
  target_link_libraries(assets_gpu_bench PRIVATE aether_asset_gpu aether_warnings)
  target_compile_definitions(assets_gpu_bench PRIVATE AETHER_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
endif()

# Pictures taken while textures are not final: needs the renderer.
if(TARGET aether_capture)
  assets_test(assets_capture_tests assets/capture_test.cpp)
  target_link_libraries(assets_capture_tests PRIVATE aether_nexus)
  target_compile_definitions(assets_capture_tests PRIVATE AETHER_EXE="$<TARGET_FILE:aether>")
  add_dependencies(assets_capture_tests aether)
  set_tests_properties(assets_capture_tests PROPERTIES TIMEOUT 300 LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")
endif()

# Texel bytes dropped after the upload and read again.
if(TARGET aether_capture)
  assets_test(assets_pixels_tests assets/pixels_test.cpp)
  target_link_libraries(assets_pixels_tests PRIVATE aether_nexus aether_render aether_asset_gpu)
  target_compile_definitions(assets_pixels_tests PRIVATE AETHER_SHADER_DIR="${AETHER_SHADER_DIR}")
  set_tests_properties(assets_pixels_tests PROPERTIES TIMEOUT 300 LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")
endif()

# Real processes: a saved scene, restarted.
assets_test(assets_restart_tests assets/restart_test.cpp)
target_link_libraries(assets_restart_tests PRIVATE aether_nexus)
add_dependencies(assets_restart_tests aether)
target_compile_definitions(assets_restart_tests PRIVATE AETHER_EXE="$<TARGET_FILE:aether>")
set_tests_properties(assets_restart_tests PROPERTIES TIMEOUT 120)
