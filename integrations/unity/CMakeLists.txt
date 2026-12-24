# Aether as a native plug-in of Unity on macOS: README.md. Not a module of the engine; built with -DAETHER_UNITY=ON only.
set(AETHER_UNITY_API "/Applications/Unity/Hub/Editor/7000.0.0a23/Unity.app/Contents/Resources/PluginAPI" CACHE PATH "Unity's plug-in headers; not copied, for their licence")

aether_add_shaders(aether_unity_shaders OUTPUT_DIR ${AETHER_SHADER_DIR} SOURCES shaders/handover.slang)

add_library(aether_unity SHARED src/plugin.mm)
target_include_directories(aether_unity PRIVATE include)
target_include_directories(aether_unity SYSTEM PRIVATE ${AETHER_UNITY_API})
target_compile_options(aether_unity PRIVATE -fobjc-arc)
target_link_libraries(aether_unity PRIVATE aether_render aether_warnings "-framework Foundation" "-framework Metal"
  "-Wl,-exported_symbol,_aether_*" "-Wl,-exported_symbol,_UnityPlugin*" "-Wl,-dead_strip")
set_target_properties(aether_unity PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/unity)
add_dependencies(aether_unity aether_render_shaders aether_unity_shaders)

# Stands in for Unity: a Metal command queue of its own, and the same calls.
add_executable(aether_unity_host host/host.mm)
target_include_directories(aether_unity_host PRIVATE include)
target_include_directories(aether_unity_host SYSTEM PRIVATE ${AETHER_UNITY_API})
target_compile_options(aether_unity_host PRIVATE -fobjc-arc)
target_link_libraries(aether_unity_host PRIVATE aether_unity aether_capture aether_warnings "-framework Foundation" "-framework Metal")
set_target_properties(aether_unity_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/unity)
