# Included from tests/CMakeLists.txt, so paths are relative to tests/.
function(assets_test name)
  aether_test(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE aether_assets aether_stb)
  target_compile_definitions(${name} PRIVATE AETHER_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
endfunction()

assets_test(assets_import_tests assets/import_test.cpp)
assets_test(assets_untrusted_tests assets/untrusted_test.cpp)
assets_test(assets_database_tests assets/database_test.cpp)
# A short mutation run; longer: AETHER_FUZZ_SECONDS=60 ./assets_fuzz_tests
assets_test(assets_fuzz_tests assets/fuzz_test.cpp)
target_include_directories(assets_fuzz_tests PRIVATE ${PROJECT_SOURCE_DIR}/engine/assets/src)
# Official Khronos models from .cache (tests/assets/fetch_samples.sh); skipped when they are absent.
add_executable(assets_samples_tests assets/samples_test.cpp support/main.cpp)
target_include_directories(assets_samples_tests PRIVATE support)
target_link_libraries(assets_samples_tests PRIVATE aether_assets aether_scene aether_platform aether_stb
  aether_doctest aether_warnings)
target_compile_definitions(assets_samples_tests PRIVATE AETHER_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
foreach(part small medium flight tangents)
  add_test(NAME assets_samples_${part} COMMAND assets_samples_tests "--test-case=samples ${part}*")
endforeach()
# No test may hang a run: TSan takes about a minute for the slowest one.
set_tests_properties(assets_import_tests assets_untrusted_tests assets_database_tests assets_fuzz_tests
  assets_samples_small assets_samples_medium assets_samples_flight assets_samples_tangents
  PROPERTIES TIMEOUT 300)
# Built everywhere so it cannot rot; run by hand on a release build.
add_executable(assets_bench assets/assets_bench.cpp)
target_link_libraries(assets_bench PRIVATE aether_assets aether_platform aether_warnings)
target_compile_definitions(assets_bench PRIVATE AETHER_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
