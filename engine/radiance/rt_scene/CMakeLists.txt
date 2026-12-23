# The scene as rays see it: acceleration structures and hit tables. Shaders: shaders/radiance/rt_scene.
add_library(aether_rt_scene STATIC src/rt_scene.cpp src/alias_table.cpp)
target_include_directories(aether_rt_scene PUBLIC include PRIVATE src)
target_link_libraries(aether_rt_scene PUBLIC aether_core aether_rhi PRIVATE aether_warnings)
