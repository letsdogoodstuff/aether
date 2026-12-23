add_library(aether_platform STATIC src/files.cpp src/pages.cpp)
target_include_directories(aether_platform PUBLIC include)
target_link_libraries(aether_platform PUBLIC aether_core PRIVATE aether_warnings)
