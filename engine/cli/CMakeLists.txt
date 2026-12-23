add_executable(aether main.cpp)
target_link_libraries(aether PRIVATE aether_nexus aether_mcp aether_warnings)
set_target_properties(aether PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/bin)
