# A project's C++ (game/): compiling it and loading it. The headers for games are beside: aether/game.h.
add_library(aether_gamecode STATIC src/build.cpp src/load.cpp)
target_include_directories(aether_gamecode PUBLIC include)
target_link_libraries(aether_gamecode PUBLIC aether_core PRIVATE aether_platform aether_warnings)
target_compile_definitions(aether_gamecode PRIVATE AETHER_GAME_INCLUDE="${CMAKE_CURRENT_SOURCE_DIR}/include")
