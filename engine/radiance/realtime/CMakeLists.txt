# Realtime diffuse GI. Shaders: shaders/radiance/realtime.
add_library(aether_realtime_gi STATIC src/realtime.cpp)
target_include_directories(aether_realtime_gi PUBLIC include PRIVATE src)
target_link_libraries(aether_realtime_gi PUBLIC aether_rt_scene aether_rhi aether_core PRIVATE aether_warnings)
