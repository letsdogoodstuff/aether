add_library(aether_mcp STATIC src/bridge.cpp src/tools.cpp)
target_include_directories(aether_mcp PUBLIC include)
# nexus only for the command registry the tool schemas are generated from.
target_link_libraries(aether_mcp PUBLIC aether_core PRIVATE aether_nexus aether_protocol aether_platform aether_warnings)
