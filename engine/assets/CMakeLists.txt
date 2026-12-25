include(dependencies.cmake)

add_library(aether_assets STATIC
  src/compress.cpp src/cooked.cpp src/database.cpp src/gltf.cpp src/hash.cpp src/material.cpp src/mesh.cpp src/pixels.cpp
  src/scene.cpp src/source.cpp src/stl.cpp src/store.cpp src/texture.cpp src/watch.cpp)
target_include_directories(aether_assets PUBLIC include PRIVATE src)
target_link_libraries(aether_assets
  PUBLIC aether_core aether_platform aether_scene
  PRIVATE aether_warnings aether_fastgltf aether_meshoptimizer aether_mikktspace aether_stb aether_bc7enc)
# Per-texel and per-byte loops: unoptimised they dominate every debug import.
set_source_files_properties(src/hash.cpp src/material.cpp src/texture.cpp PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")
