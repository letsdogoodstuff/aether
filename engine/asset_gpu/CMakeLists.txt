# Cooked assets on the GPU, and what the renderer and ray tracing take of them. It does not depend on
# engine/render, so that render can depend on it.
add_library(aether_asset_gpu STATIC src/asset_gpu.cpp)
target_include_directories(aether_asset_gpu PUBLIC include)
target_link_libraries(aether_asset_gpu
  PUBLIC aether_assets aether_rhi aether_rt_scene
  PRIVATE aether_warnings)

# render::MeshSource over the asset database: CPU data only, for scene extraction.
add_library(aether_asset_mesh_source STATIC src/mesh_source.cpp)
target_include_directories(aether_asset_mesh_source PUBLIC include)
target_link_libraries(aether_asset_mesh_source PUBLIC aether_assets aether_render PRIVATE aether_warnings)
