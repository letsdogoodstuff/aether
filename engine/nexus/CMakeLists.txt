# The client side of the socket: what the CLI, MCP bridge and Preview need.
add_library(aether_protocol STATIC src/protocol.cpp src/project.cpp)
target_include_directories(aether_protocol PUBLIC include)
target_link_libraries(aether_protocol PUBLIC aether_core PRIVATE aether_platform aether_warnings)

# The engine side. The player must not link this.
add_library(aether_nexus STATIC
  src/shape.cpp src/registry.cpp src/editor.cpp src/engine.cpp src/query.cpp src/commands_query.cpp src/commands_scene.cpp
  src/commands_txn.cpp src/commands_sim.cpp
  src/commands_animation.cpp src/commands_physics.cpp src/commands_script.cpp src/commands_input.cpp src/recovery.cpp src/server.cpp src/commands_assets.cpp
  src/commands_audio.cpp src/commands_nav.cpp src/commands_save.cpp)
target_link_libraries(aether_nexus PUBLIC aether_protocol aether_scene PRIVATE aether_animation aether_assets aether_audio aether_physics aether_navigation aether_script aether_script_tools aether_ui aether_input aether_platform aether_warnings)
if(TARGET aether_capture)
  target_sources(aether_nexus PRIVATE src/commands_render.cpp src/commands_video.cpp)
  target_link_libraries(aether_nexus PRIVATE aether_capture aether_video)
  target_compile_definitions(aether_nexus PRIVATE AETHER_RENDER AETHER_SHADER_DIR="${AETHER_SHADER_DIR}")
endif()
if(TARGET aether_viewer)
  target_sources(aether_nexus PRIVATE src/commands_window.cpp)
  target_link_libraries(aether_nexus PRIVATE aether_viewer)
  target_compile_definitions(aether_nexus PRIVATE AETHER_WINDOW)
endif()
