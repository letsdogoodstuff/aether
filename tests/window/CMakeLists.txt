add_executable(window_tests ../support/main.cpp input_test.cpp window_test.cpp film.mm)
target_include_directories(window_tests PRIVATE ../support .. ../../engine/cli)
target_compile_options(window_tests PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
target_compile_definitions(window_tests PRIVATE AETHER_SHADER_DIR="${AETHER_SHADER_DIR}")
target_link_libraries(window_tests PRIVATE aether_rhi_testing aether_nexus aether_protocol aether_viewer SDL3::SDL3 aether_doctest aether_test_system aether_warnings
  "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo")
add_test(NAME window.input COMMAND window_tests --source-file=*input_test.cpp)
# Opens small windows on the attached displays for some seconds, without taking the keyboard.
add_test(NAME window.window COMMAND window_tests --source-file=*window_test.cpp)
set_tests_properties(window.window PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "MTL_DEBUG_LAYER=1")

add_executable(window_bench bench.cpp)
target_compile_definitions(window_bench PRIVATE AETHER_SHADER_DIR="${AETHER_SHADER_DIR}")
target_link_libraries(window_bench PRIVATE aether_nexus aether_viewer SDL3::SDL3 aether_warnings)
