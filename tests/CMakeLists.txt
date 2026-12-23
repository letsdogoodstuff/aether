function(aether_test name)
  add_executable(${name} ${ARGN} support/main.cpp)
  target_include_directories(${name} PRIVATE support)
  target_link_libraries(${name} PRIVATE aether_scene aether_platform aether_doctest aether_warnings)
  add_test(NAME ${name} COMMAND ${name})
endfunction()

aether_test(core_tests core/error_json_test.cpp core/id_log_jobs_test.cpp)
aether_test(platform_tests platform/files_test.cpp)
aether_test(scene_tests scene/schema_test.cpp scene/world_test.cpp scene/snapshot_test.cpp scene/serialize_test.cpp scene/apply_test.cpp
  scene/model_test.cpp scene/limits_test.cpp)

# Built everywhere so it cannot rot; run by hand: cmake --build --preset release --target bench
add_executable(scene_bench bench/scene_bench.cpp)
target_link_libraries(scene_bench PRIVATE aether_scene aether_platform aether_warnings)
add_custom_target(bench COMMAND scene_bench DEPENDS scene_bench USES_TERMINAL)

include(nexus/tests.cmake)
include(assets/tests.cmake)
if(TARGET aether_rhi)
  add_subdirectory(shader)
  add_subdirectory(rhi)
  add_subdirectory(render)
  add_subdirectory(radiance/reference)
  add_subdirectory(radiance/realtime)
  add_subdirectory(radiance/reflections)
  add_subdirectory(window)
endif()
