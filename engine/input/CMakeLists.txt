add_library(aether_input STATIC src/input.cpp)
target_include_directories(aether_input PUBLIC include)
target_link_libraries(aether_input PUBLIC aether_core PRIVATE aether_warnings)
