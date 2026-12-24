include(dependencies.cmake)

add_library(aether_physics STATIC src/physics.cpp)
target_include_directories(aether_physics PUBLIC include)
target_link_libraries(aether_physics PUBLIC aether_scene PRIVATE aether_jolt aether_warnings)
