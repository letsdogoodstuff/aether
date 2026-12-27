cmake_minimum_required(VERSION 3.30)
project(aether LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# CLAUDE.md: at most 6 build jobs, whatever invokes Ninja. The machine that builds for Windows has 8 cores to itself.
set(AETHER_JOBS 6 CACHE STRING "Compile and link jobs at a time")
set_property(GLOBAL PROPERTY JOB_POOLS aether_jobs=${AETHER_JOBS})
set(CMAKE_JOB_POOL_COMPILE aether_jobs)
set(CMAKE_JOB_POOL_LINK aether_jobs)

find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
  set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
  set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
endif()

# Sanitizers apply to third-party code too, so this precedes the dependencies.
set(AETHER_SANITIZE "" CACHE STRING "Value for -fsanitize=, empty for none")
if(AETHER_SANITIZE)
  add_compile_options(-fsanitize=${AETHER_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=${AETHER_SANITIZE})
endif()

if(WIN32)
  include(cmake/windows.cmake)
endif()

# Warnings are errors for our code only.
add_library(aether_warnings INTERFACE)
target_compile_options(aether_warnings INTERFACE
  $<IF:$<BOOL:${WIN32}>,/W4,-Wall -Wextra> -Wpedantic -Werror -Wshadow -Wconversion -Wsign-conversion -Wdouble-promotion
  -Wold-style-cast -Wnon-virtual-dtor -Woverloaded-virtual -Wimplicit-fallthrough
  # What Apple's clang does not warn of: fields left to their defaults by name, and __COUNTER__, which doctest needs.
  $<$<BOOL:${WIN32}>:-Wno-missing-designated-field-initializers> $<$<BOOL:${WIN32}>:-Wno-c2y-extensions>)
if(WIN32)
  aether_windows_program(aether_warnings)
endif()

include(cmake/dependencies.cmake)

add_subdirectory(engine/core)
add_subdirectory(engine/platform)
add_subdirectory(engine/scene)
add_subdirectory(engine/physics)
add_subdirectory(engine/navigation)
add_subdirectory(engine/script)
add_subdirectory(engine/input)
add_subdirectory(engine/ui)
add_subdirectory(engine/assets)
add_subdirectory(engine/animation)
add_subdirectory(engine/audio)
add_subdirectory(engine/net)
add_subdirectory(engine/terrain)
add_subdirectory(engine/game)
# rhi has a Metal backend; the one for Direct3D 12 is being written.
option(AETHER_GRAPHICS "Build what draws" ${APPLE})
if(AETHER_GRAPHICS)
  if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_COMPILER_LAUNCHER ${CMAKE_CXX_COMPILER_LAUNCHER})
  endif()
  add_subdirectory(engine/rhi)
  add_subdirectory(engine/shader)
  add_subdirectory(engine/radiance/rt_scene)
  add_subdirectory(engine/radiance/realtime)
  add_subdirectory(engine/radiance/reflections)
  add_subdirectory(engine/radiance/reference)
  add_subdirectory(engine/render)
  add_subdirectory(engine/asset_gpu)
  add_subdirectory(engine/video)
  option(AETHER_WITH_WINDOW "Build the window; on Windows it was never run" ${APPLE})
  if(AETHER_WITH_WINDOW)
    add_subdirectory(engine/window)
  endif()
endif()
add_subdirectory(engine/nexus)
add_subdirectory(engine/mcp)
add_subdirectory(engine/cli)
if(TARGET aether_viewer)
  add_subdirectory(engine/player)
endif()

option(AETHER_UNITY "Build the plug-in for Unity in integrations/unity" OFF)
if(AETHER_UNITY)
  add_subdirectory(integrations/unity)
endif()

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
  if(APPLE AND AETHER_GRAPHICS)  # after tests, whose path tracer shader it uses
    add_subdirectory(benchmarks/unreal EXCLUDE_FROM_ALL)
  endif()
endif()

if(AETHER_GODOT)
  add_subdirectory(integrations/godot)
endif()
