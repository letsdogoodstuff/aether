# RtScene, the reference tracer and their tests without the rest of the engine:
#   cmake -S tests/radiance/reference/standalone -B build/reference -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build/reference
cmake_minimum_required(VERSION 3.30)
project(aether_reference_standalone LANGUAGES C CXX OBJCXX)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_OBJCXX_STANDARD 23)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set_property(GLOBAL PROPERTY JOB_POOLS aether_jobs=6)
set(CMAKE_JOB_POOL_COMPILE aether_jobs)
set(CMAKE_JOB_POOL_LINK aether_jobs)
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
  set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
  set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
  set(CMAKE_OBJCXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
endif()
add_library(aether_warnings INTERFACE)
target_compile_options(aether_warnings INTERFACE
  -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wsign-conversion -Wdouble-promotion
  -Wold-style-cast -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough)
set(PROJECT_SOURCE_DIR "${ROOT}")  # dependencies.cmake keeps its downloads below it
include(${ROOT}/cmake/dependencies.cmake)
enable_testing()
foreach(module core platform scene assets rhi shader radiance/rt_scene radiance/reference)
  add_subdirectory(${ROOT}/engine/${module} ${module})
endforeach()
add_subdirectory(${ROOT}/tests/radiance/reference tests)
