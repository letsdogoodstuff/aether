# Recast Navigation 1.6.0, zlib: the walkable mesh (Recast), its queries (Detour), and of DetourCrowd the path corridor,
# the obstacle avoidance and the local boundary, without its crowd. Pinned like cmake/dependencies.cmake.
aether_fetch(recast recastnavigation/recastnavigation 6dc1667f580357e8a2154c28b7867bea7e8ad3a7
  f565cc91b85df95a656cfc672e41c02e8aa44ba2363905aa8277ce20ea87491d)
file(GLOB recast_sources CONFIGURE_DEPENDS ${recast_SOURCE_DIR}/Recast/Source/*.cpp ${recast_SOURCE_DIR}/Detour/Source/*.cpp)
list(APPEND recast_sources ${recast_SOURCE_DIR}/DetourCrowd/Source/DetourPathCorridor.cpp
  ${recast_SOURCE_DIR}/DetourCrowd/Source/DetourObstacleAvoidance.cpp ${recast_SOURCE_DIR}/DetourCrowd/Source/DetourLocalBoundary.cpp)
add_library(aether_recast STATIC ${recast_sources})
target_include_directories(aether_recast SYSTEM PUBLIC ${recast_SOURCE_DIR}/Recast/Include ${recast_SOURCE_DIR}/Detour/Include
  ${recast_SOURCE_DIR}/DetourCrowd/Include)
target_compile_options(aether_recast PRIVATE -w)
