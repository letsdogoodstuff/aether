add_library(aether_scene STATIC
  src/cloud_cover.cpp src/diff.cpp src/schema.cpp src/serialize.cpp src/world.cpp)
target_include_directories(aether_scene PUBLIC include)
# scene must not depend on platform: it produces and consumes strings, callers do the file IO.
target_link_libraries(aether_scene PUBLIC aether_core PRIVATE aether_terrain aether_warnings aether_entt)
# A component without fields is still one that can be asked for.
target_compile_definitions(aether_scene PRIVATE ENTT_NO_ETO)
