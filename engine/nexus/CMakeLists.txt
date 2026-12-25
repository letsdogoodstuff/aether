# The client side of the socket: what the CLI, MCP bridge and Preview need.
add_library(aether_protocol STATIC src/protocol.cpp src/project.cpp src/guard_report.cpp)
target_include_directories(aether_protocol PUBLIC include)
target_link_libraries(aether_protocol PUBLIC aether_core PRIVATE aether_platform aether_warnings)

# The engine side. The player must not link this.
add_library(aether_nexus STATIC
  src/shape.cpp src/registry.cpp src/editor.cpp src/engine.cpp src/query.cpp src/commands_query.cpp src/commands_scene.cpp
  src/commands_txn.cpp src/commands_sim.cpp
  src/commands_animation.cpp src/commands_physics.cpp src/commands_script.cpp src/commands_author.cpp src/commands_input.cpp src/recovery.cpp src/server.cpp src/commands_assets.cpp
  src/commands_audio.cpp src/commands_nav.cpp src/commands_save.cpp src/commands_document.cpp
  src/commands_mesh.cpp src/made_meshes.cpp src/commands_net.cpp src/commands_pick.cpp src/commands_game.cpp src/commands_terrain.cpp src/commands_guard.cpp src/packing.cpp)
target_link_libraries(aether_nexus PUBLIC aether_protocol aether_scene aether_net PRIVATE aether_gamecode aether_animation aether_assets aether_audio aether_physics aether_navigation aether_script aether_script_tools aether_ui aether_input aether_platform aether_terrain aether_warnings)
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

# The same engine for a shipped game: no server and no compiler, so nothing outside the process can give it a command.
get_target_property(game_sources aether_nexus SOURCES)
list(REMOVE_ITEM game_sources src/server.cpp)
add_library(aether_nexus_game STATIC ${game_sources})
target_link_libraries(aether_nexus_game PUBLIC aether_protocol aether_scene aether_net PRIVATE aether_gamecode aether_animation aether_assets aether_audio aether_physics aether_navigation aether_script aether_script_shipped aether_ui aether_input aether_platform aether_terrain aether_warnings)
target_include_directories(aether_nexus_game PUBLIC include)
target_compile_definitions(aether_nexus_game PRIVATE AETHER_SHIPPED)
if(TARGET aether_capture)
  target_link_libraries(aether_nexus_game PRIVATE aether_capture aether_video)
  target_compile_definitions(aether_nexus_game PRIVATE AETHER_RENDER AETHER_SHADER_DIR="")  # the game says where
endif()
if(TARGET aether_viewer)
  target_link_libraries(aether_nexus_game PRIVATE aether_viewer)
  target_compile_definitions(aether_nexus_game PRIVATE AETHER_WINDOW)
endif()

if(TARGET aether_viewer)
  target_sources(aether_nexus PRIVATE src/export.cpp $<IF:$<PLATFORM_ID:Windows>,src/export_windows.cpp,src/export_macos.cpp>)
  target_link_libraries(aether_nexus PRIVATE aether_shader_package aether_shader_pipelines)
else()
  target_sources(aether_nexus PRIVATE src/export.cpp src/export_none.cpp)
endif()
if(NOT TARGET aether_capture)
  set_source_files_properties(src/export.cpp PROPERTIES COMPILE_DEFINITIONS AETHER_SHADER_DIR="")
endif()
