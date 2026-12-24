# Jolt Physics 5.7.0, MIT: rigid bodies and the character. Pinned like cmake/dependencies.cmake. The library is declared
# here from its sources, without the GPU compute parts, which stay empty as none of the JPH_USE_* switches is set.
aether_fetch(jolt jrouwe/JoltPhysics cf16769bb0ede9c45d57d06068ff0689e9702f5c
  4a6b3fed152fd0fa3d9a855f0e8ed06e74ecd5fa1021ae2e1fc3249c30d769bd)
file(GLOB_RECURSE jolt_sources CONFIGURE_DEPENDS ${jolt_SOURCE_DIR}/Jolt/*.cpp)
add_library(aether_jolt STATIC ${jolt_sources})
target_include_directories(aether_jolt SYSTEM PUBLIC ${jolt_SOURCE_DIR})
target_compile_options(aether_jolt PRIVATE -w)
