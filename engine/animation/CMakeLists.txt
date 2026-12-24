include(dependencies.cmake)

add_library(aether_animation STATIC src/animation.cpp src/library.cpp src/player.cpp)
target_include_directories(aether_animation PUBLIC include)
target_link_libraries(aether_animation PUBLIC aether_scene PRIVATE aether_assets aether_ozz aether_warnings)
