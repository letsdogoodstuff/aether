# The Metal backend. Another backend would be another source list behind the same headers.
add_library(aether_rhi STATIC
  src/types.cpp
  src/metal/commands.mm src/metal/device.mm src/metal/pipelines.mm src/metal/resources.mm
  src/metal/swapchain.mm)
target_include_directories(aether_rhi PUBLIC include)
target_compile_options(aether_rhi PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
target_link_libraries(aether_rhi
  PUBLIC aether_core
  PRIVATE aether_warnings "-framework CoreGraphics" "-framework Foundation" "-framework Metal" "-framework MetalFX" "-framework QuartzCore")
