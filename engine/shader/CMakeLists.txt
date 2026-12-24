include(cmake/slang.cmake)
include(cmake/shaders.cmake)

# Loading compiled shaders. All the Player links.
add_library(aether_shader_package STATIC src/hash.cpp src/package.cpp)
target_include_directories(aether_shader_package PUBLIC include PRIVATE src)
target_link_libraries(aether_shader_package PUBLIC aether_rhi PRIVATE aether_platform aether_warnings)

# Compiling, caching and reloading them. For the Editor, tools and tests.
add_library(aether_shader STATIC src/compiler.cpp src/reload.cpp)
target_compile_definitions(aether_shader PRIVATE AETHER_SHADER_MODULE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/modules")
if(WIN32)
  target_compile_definitions(aether_shader PRIVATE AETHER_DXC_VERSION="1.10.2611")
endif()
target_link_libraries(aether_shader PUBLIC aether_shader_package PRIVATE aether_platform aether_warnings slang::slang)

# Compiling pipelines when a game is exported, without Slang.
add_library(aether_shader_pipelines STATIC src/pipelines.cpp)
target_include_directories(aether_shader_pipelines PUBLIC include)
target_link_libraries(aether_shader_pipelines PUBLIC aether_core PRIVATE aether_rhi aether_platform aether_warnings)

add_executable(aether_shaderc tools/shaderc.cpp)
target_link_libraries(aether_shaderc PRIVATE aether_shader aether_platform aether_warnings)
