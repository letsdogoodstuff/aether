if(WIN32)  # Direct3D 12 behind the same headers; until its sources are there, the types alone, which is what the shader compiler needs
  include(cmake/d3d12.cmake OPTIONAL RESULT_VARIABLE d3d12)
  if(NOT d3d12)
    add_library(aether_rhi STATIC src/types.cpp)
    target_include_directories(aether_rhi PUBLIC include)
    target_link_libraries(aether_rhi PUBLIC aether_core PRIVATE aether_warnings)
  endif()
  return()
endif()

# The Metal backend.
add_library(aether_rhi STATIC
  src/types.cpp
  src/metal/commands.mm src/metal/device.mm src/metal/pipelines.mm src/metal/resources.mm
  src/metal/swapchain.mm)
target_include_directories(aether_rhi PUBLIC include)
target_compile_options(aether_rhi PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
target_link_libraries(aether_rhi
  PUBLIC aether_core
  PRIVATE aether_warnings "-framework CoreGraphics" "-framework Foundation" "-framework Metal" "-framework MetalFX" "-framework QuartzCore")

# For tests only: devices that fail or stand still.
add_library(aether_rhi_testing STATIC EXCLUDE_FROM_ALL src/metal/testing.mm)
target_include_directories(aether_rhi_testing PUBLIC src)
target_compile_options(aether_rhi_testing PRIVATE -fobjc-arc)
target_link_libraries(aether_rhi_testing PUBLIC aether_rhi PRIVATE aether_warnings)
