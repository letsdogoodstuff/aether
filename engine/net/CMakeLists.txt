# Network play between games: what carries a table's messages. No engine types, so that it can be tested and fuzzed alone.
add_library(aether_net STATIC src/memory.cpp src/link.cpp src/noise.cpp src/tcp.cpp)
target_include_directories(aether_net PUBLIC include)
target_link_libraries(aether_net PRIVATE aether_platform aether_sodium aether_warnings)
