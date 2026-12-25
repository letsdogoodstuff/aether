include(dependencies.cmake)

# Running scripts. This is all a game needs.
add_library(aether_script STATIC src/runtime.cpp)
target_include_directories(aether_script PUBLIC include)
target_link_libraries(aether_script PUBLIC aether_scene PRIVATE aether_platform aether_quickjs aether_warnings)

# Checking scripts and turning TypeScript into JavaScript: for the development engine.
add_library(aether_script_tools STATIC src/toolchain.cpp)
target_include_directories(aether_script_tools PUBLIC include)
target_link_libraries(aether_script_tools PUBLIC aether_core PRIVATE aether_platform aether_quickjs aether_warnings)
target_compile_definitions(aether_script_tools PRIVATE
  AETHER_TYPESCRIPT_DIR="${typescript_SOURCE_DIR}/lib"
  AETHER_BLANK_SPACE_DIR="${ts-blank-space_SOURCE_DIR}/out"
  AETHER_TOOLCHAIN_JS="${CMAKE_CURRENT_SOURCE_DIR}/src/toolchain.js")

# The same interface without a compiler: a shipped game carries its scripts compiled.
add_library(aether_script_shipped STATIC src/toolchain.cpp)
target_include_directories(aether_script_shipped PUBLIC include)
target_compile_definitions(aether_script_shipped PRIVATE AETHER_SHIPPED)
target_link_libraries(aether_script_shipped PUBLIC aether_core PRIVATE aether_platform aether_warnings)
