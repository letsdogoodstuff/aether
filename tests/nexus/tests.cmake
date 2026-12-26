# Included from tests/CMakeLists.txt, so paths are relative to tests/.
function(nexus_test name)
  aether_test(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE aether_nexus aether_protocol)
endfunction()

nexus_test(nexus_engine_tests nexus/engine_test.cpp)
nexus_test(nexus_server_tests nexus/server_test.cpp)
nexus_test(nexus_fuzz_tests nexus/fuzz_test.cpp)
nexus_test(nexus_net_tests nexus/net_test.cpp)
target_compile_definitions(nexus_net_tests PRIVATE AETHER_SAMPLES="${PROJECT_SOURCE_DIR}/samples")
nexus_test(nexus_pick_tests nexus/pick_test.cpp)
target_link_libraries(nexus_pick_tests PRIVATE aether_stb)
set_tests_properties(nexus_pick_tests PROPERTIES TIMEOUT 300)

nexus_test(nexus_mcp_tests nexus/mcp_test.cpp)
target_link_libraries(nexus_mcp_tests PRIVATE aether_mcp)
add_dependencies(nexus_mcp_tests aether)
target_compile_definitions(nexus_mcp_tests PRIVATE
  AETHER_EXE="$<TARGET_FILE:aether>"
  AETHER_TRANSCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/nexus/mcp_room_transcript.jsonl"
  AETHER_TRANSCRIPT_OUT="${CMAKE_CURRENT_BINARY_DIR}/mcp_room_actual.jsonl")

nexus_test(nexus_new_project_tests nexus/new_project_test.cpp)
add_dependencies(nexus_new_project_tests aether)
target_compile_definitions(nexus_new_project_tests PRIVATE AETHER_EXE="$<TARGET_FILE:aether>")

nexus_test(nexus_review_tests nexus/review_test.cpp)
target_link_libraries(nexus_review_tests PRIVATE aether_mcp)
add_dependencies(nexus_review_tests aether)
target_compile_definitions(nexus_review_tests PRIVATE AETHER_EXE="$<TARGET_FILE:aether>")

# One binary, several CTest entries, so that `ctest -j` runs the slow parts side by side. The kill
# tests are one per seed; everything else is in the first entry.
add_executable(nexus_recovery_tests nexus/recovery_test.cpp support/main.cpp)
target_include_directories(nexus_recovery_tests PRIVATE support)
target_link_libraries(nexus_recovery_tests PRIVATE aether_nexus aether_protocol aether_scene aether_platform
  aether_doctest aether_test_system aether_warnings)
add_test(NAME nexus_recovery_tests COMMAND nexus_recovery_tests "--test-case-exclude=kill*")
foreach(seed 1 2 3 4)
  add_test(NAME nexus_recovery_kill_${seed} COMMAND nexus_recovery_tests "--test-case=kill*seed ${seed}")
endforeach()
add_dependencies(nexus_recovery_tests aether)
target_compile_definitions(nexus_recovery_tests PRIVATE AETHER_EXE="$<TARGET_FILE:aether>")

# Acceptance 6. There is no Player yet; this guards the rule it depends on: everything the runtime
# modules pull in is free of the command server.
add_executable(runtime_probe nexus/runtime_probe.cpp)
target_link_libraries(runtime_probe PRIVATE aether_warnings
  "$<LINK_LIBRARY:WHOLE_ARCHIVE,aether_core,aether_platform,aether_scene>")
set(symbols_of_probe $<TARGET_FILE:runtime_probe>)
set(symbols_of_server $<TARGET_FILE:aether>)
if(WIN32)
  set(symbols_of_probe ${CMAKE_CURRENT_BINARY_DIR}/runtime_probe.map)
  set(symbols_of_server ${CMAKE_CURRENT_BINARY_DIR}/nexus_engine_tests.map)
  target_link_options(runtime_probe PRIVATE "/MAP:${symbols_of_probe}")
  target_link_options(nexus_engine_tests PRIVATE "/MAP:${symbols_of_server}")
endif()
add_test(NAME player_has_no_command_server
  COMMAND ${CMAKE_COMMAND} -DPROBE=${symbols_of_probe} -DSERVER=${symbols_of_server}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/nexus/check_symbols.cmake)

# Built everywhere so it cannot rot; run by hand on a release build.
add_executable(nexus_bench bench/nexus_bench.cpp)
target_link_libraries(nexus_bench PRIVATE aether_nexus aether_protocol aether_platform aether_warnings)

if(TARGET aether_render)
  nexus_test(nexus_ticks_tests nexus/ticks_test.cpp)
  target_link_libraries(nexus_ticks_tests PRIVATE aether_render)
  nexus_test(nexus_new_level_tests nexus/new_level_test.cpp animation/figure_gltf.cpp)
  target_link_libraries(nexus_new_level_tests PRIVATE aether_render aether_stb)
  target_compile_definitions(nexus_new_level_tests PRIVATE AETHER_DOCS="${PROJECT_SOURCE_DIR}/docs")
  nexus_test(nexus_mesh_tests nexus/mesh_test.cpp)
  set_tests_properties(nexus_mesh_tests PROPERTIES TIMEOUT 120 LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")
  nexus_test(nexus_film_tests nexus/film_test.cpp)
  target_link_libraries(nexus_film_tests PRIVATE aether_assets)
  set_tests_properties(nexus_film_tests PROPERTIES TIMEOUT 120 LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")
  nexus_test(nexus_lost_tests nexus/lost_test.cpp)
  target_link_libraries(nexus_lost_tests PRIVATE aether_rhi_testing)
  set_tests_properties(nexus_lost_tests PROPERTIES TIMEOUT 120 LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")
endif()

nexus_test(nexus_animation_tests nexus/animation_test.cpp animation/figure_gltf.cpp)
target_link_libraries(nexus_animation_tests PRIVATE aether_stb)
nexus_test(nexus_waiting_tests nexus/waiting_test.cpp animation/figure_gltf.cpp)
target_link_libraries(nexus_waiting_tests PRIVATE aether_stb aether_script_tools)
target_compile_definitions(nexus_waiting_tests PRIVATE AETHER_DOCS="${PROJECT_SOURCE_DIR}/docs")
nexus_test(nexus_physics_tests nexus/physics_test.cpp)
nexus_test(nexus_terrain_tests nexus/terrain_test.cpp)
nexus_test(nexus_cooking_tests nexus/cooking_test.cpp)
# One binary, several CTest entries, so that `ctest -j` runs them side by side: the 48 parts of the sweep over the
# physics record in four groups, everything else in the first.
add_executable(nexus_save_tests nexus/save_test.cpp support/main.cpp)
target_include_directories(nexus_save_tests PRIVATE support)
target_link_libraries(nexus_save_tests PRIVATE aether_nexus aether_protocol aether_scene aether_platform aether_script
  aether_doctest aether_test_system aether_warnings)
add_test(NAME nexus_save_tests COMMAND nexus_save_tests "--test-case-exclude=any four bytes*")
foreach(group RANGE 1 4)
  set(parts "")
  foreach(part RANGE ${group} 48 4)
    list(APPEND parts "*part ${part} of 48")
  endforeach()
  list(JOIN parts "," parts)
  add_test(NAME nexus_save_sweep_${group} COMMAND nexus_save_tests "--test-case=${parts}")
endforeach()

# One binary, two CTest entries: nearly every case starts the TypeScript compiler, which takes over a second on a slow
# processor. Divided by place in the file, so that a case is always in one of them, a new one too.
# In its last lines doctest counts the cases of both for each.
add_executable(nexus_script_tests nexus/script_test.cpp support/main.cpp)
target_include_directories(nexus_script_tests PRIVATE support)
target_link_libraries(nexus_script_tests PRIVATE aether_nexus aether_protocol aether_scene aether_platform aether_script_tools
  aether_doctest aether_test_system aether_warnings)
add_test(NAME nexus_script_tests COMMAND nexus_script_tests --last=25)
add_test(NAME nexus_script_later_tests COMMAND nexus_script_tests --first=26)
target_compile_definitions(nexus_script_tests PRIVATE AETHER_DOCS="${PROJECT_SOURCE_DIR}/docs")
nexus_test(nexus_author_tests nexus/author_test.cpp)
nexus_test(nexus_input_tests nexus/input_test.cpp)
target_link_libraries(nexus_input_tests PRIVATE aether_input)
target_compile_definitions(nexus_input_tests PRIVATE AETHER_DOCS="${PROJECT_SOURCE_DIR}/docs")
if(TARGET aether_render)
  target_link_libraries(nexus_input_tests PRIVATE aether_render)
  target_compile_definitions(nexus_input_tests PRIVATE AETHER_RENDER)
endif()
nexus_test(nexus_audio_tests nexus/audio_test.cpp)

nexus_test(nexus_nav_tests nexus/nav_test.cpp)
target_compile_definitions(nexus_nav_tests PRIVATE AETHER_DOCS="${PROJECT_SOURCE_DIR}/docs")
aether_test(navigation_tests navigation/navigation_test.cpp)
target_link_libraries(navigation_tests PRIVATE aether_navigation)

nexus_test(nexus_ui_tests nexus/ui_test.cpp)
target_compile_definitions(nexus_ui_tests PRIVATE AETHER_DOCS="${PROJECT_SOURCE_DIR}/docs")

# A shipped game: the engine as the player links it, and, where there is one, the player itself.
aether_test(nexus_game_tests nexus/game_test.cpp)
target_link_libraries(nexus_game_tests PRIVATE aether_nexus_game aether_protocol)
target_compile_definitions(nexus_game_tests PRIVATE AETHER_DOCS="${PROJECT_SOURCE_DIR}/docs" AETHER_DRAWS=$<TARGET_EXISTS:aether_capture>)
if(TARGET aether_player AND NOT (WIN32 AND CMAKE_BUILD_TYPE STREQUAL "Debug"))  # whose runtime nobody may hand on
  # The same file twice: what the export writes (no GPU), and how the application plays (opens its window).
  foreach(kind nexus_export_tests nexus_export_run_tests)
    nexus_test(${kind} nexus/export_test.cpp)
    add_dependencies(${kind} aether aether_player nexus_game_tests)
    target_link_libraries(${kind} PRIVATE aether_shader_pipelines)
    target_compile_definitions(${kind} PRIVATE AETHER_EXE="$<TARGET_FILE:aether>" AETHER_PLAYER="$<TARGET_FILE:aether_player>" AETHER_GAME_TESTS="$<TARGET_FILE:nexus_game_tests>"
      AETHER_SOURCE="${PROJECT_SOURCE_DIR}" AETHER_BUILD="${PROJECT_BINARY_DIR}")
  endforeach()
  target_compile_definitions(nexus_export_run_tests PRIVATE AETHER_GPU_TEST)
  target_link_libraries(nexus_export_run_tests PRIVATE aether_test_display)
  set_tests_properties(nexus_export_run_tests PROPERTIES LABELS gpu RESOURCE_LOCK gpu)
  set(maps "")
  if(WIN32)
    foreach(program aether_player aether)
      target_link_options(${program} PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/${program}.map")
    endforeach()
    set(maps -DPROGRAM_MAP=${CMAKE_CURRENT_BINARY_DIR}/aether_player.map -DSERVER_MAP=${CMAKE_CURRENT_BINARY_DIR}/aether.map
      -DBROUGHT=${PROJECT_BINARY_DIR}/bin/redist)
  endif()
  add_test(NAME player_program_takes_no_commands
    COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:aether_player> -DSERVER=$<TARGET_FILE:aether> ${maps}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/nexus/check_player.cmake)
endif()
nexus_test(nexus_cpp_tests nexus/cpp_test.cpp)
target_link_libraries(nexus_cpp_tests PRIVATE aether_gamecode)
set_tests_properties(nexus_cpp_tests PROPERTIES TIMEOUT 300)

# A game that crashes: the engine as its own process.
nexus_test(nexus_guard_tests nexus/guard_test.cpp)
add_dependencies(nexus_guard_tests aether)
target_compile_definitions(nexus_guard_tests PRIVATE AETHER_EXE="$<TARGET_FILE:aether>")
set_tests_properties(nexus_guard_tests PROPERTIES TIMEOUT 300)
if(WIN32)  # until it has been seen what they need there
  set_tests_properties(nexus_guard_tests PROPERTIES TIMEOUT 600)
endif()

# What `aether new` remembers as allowed to run C++ goes into the build, not into the user's own folder.
foreach(made nexus_new_project_tests nexus_export_tests nexus_player_tests nexus_review_tests nexus_recovery_tests)
  if(TEST ${made})
    set_property(TEST ${made} APPEND PROPERTY ENVIRONMENT "AETHER_USER_FOLDER=${CMAKE_BINARY_DIR}/test-user")
  endif()
endforeach()
