# The reference path tracer. Shaders: shaders/radiance/reference, with the surface model of shaders/brdf.slang.
add_library(aether_reference STATIC src/reference.cpp src/exr.cpp)
target_include_directories(aether_reference PUBLIC include PRIVATE src)
target_link_libraries(aether_reference PUBLIC aether_core aether_rt_scene PRIVATE aether_warnings)
