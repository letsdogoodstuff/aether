# Realtime reflections. Shaders: shaders/radiance/reflections.
add_library(aether_reflections STATIC src/reflections.cpp)
target_include_directories(aether_reflections PUBLIC include PRIVATE src)
target_link_libraries(aether_reflections PUBLIC aether_realtime_gi aether_rt_scene aether_rhi aether_core PRIVATE aether_warnings)
