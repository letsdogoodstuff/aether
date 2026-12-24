include(dependencies.cmake)

add_library(aether_navigation STATIC src/mesh.cpp src/walkers.cpp)
target_include_directories(aether_navigation PUBLIC include)
target_link_libraries(aether_navigation PUBLIC aether_core PRIVATE aether_recast aether_warnings)
