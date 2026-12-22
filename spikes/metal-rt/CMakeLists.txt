cmake_minimum_required(VERSION 3.28)
project(aether_metal_rt_spike LANGUAGES CXX OBJCXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_OBJCXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(AIR ${CMAKE_BINARY_DIR}/rt.air)
set(LIB ${CMAKE_BINARY_DIR}/rt.metallib)
add_custom_command(OUTPUT ${LIB}
  COMMAND xcrun -sdk macosx metal -std=metal3.2 -O2 -Wall -I ${CMAKE_SOURCE_DIR}/src
          -c ${CMAKE_SOURCE_DIR}/shaders/rt.metal -o ${AIR}
  COMMAND xcrun -sdk macosx metallib ${AIR} -o ${LIB}
  DEPENDS shaders/rt.metal src/shared.h VERBATIM)
add_custom_target(shaders ALL DEPENDS ${LIB})

add_executable(metal-rt src/main.mm src/gpu.mm src/bench.mm src/scenes.cpp src/cpu_ref.cpp)
target_compile_options(metal-rt PRIVATE -Wall -Wextra $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
target_compile_definitions(metal-rt PRIVATE METALLIB_PATH="${LIB}")
target_link_libraries(metal-rt PRIVATE "-framework Foundation" "-framework Metal" "-framework MetalFX"
  "-framework CoreGraphics" "-framework ImageIO" "-framework UniformTypeIdentifiers")
add_dependencies(metal-rt shaders)
