add_library(aether_scene STATIC
  src/diff.cpp src/schema.cpp src/serialize.cpp src/world.cpp)
target_include_directories(aether_scene PUBLIC include)
# scene must not depend on platform: it produces and consumes strings, callers do the file IO.
target_link_libraries(aether_scene PUBLIC aether_core PRIVATE aether_warnings aether_entt)
