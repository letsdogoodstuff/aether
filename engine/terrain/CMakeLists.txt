add_library(aether_terrain STATIC src/field.cpp src/mesher.cpp src/parse.cpp src/query.cpp src/shapes.cpp)
target_include_directories(aether_terrain PUBLIC include)
target_link_libraries(aether_terrain PUBLIC aether_core PRIVATE aether_warnings)
# The same strokes give the same voxels on every machine: no multiply and add in one instruction, which one machine
# has and another not. Optimised in debug builds too, which would otherwise take seconds for a board.
target_compile_options(aether_terrain PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/fp:precise,-ffp-contract=off> $<$<CONFIG:Debug>:$<IF:$<CXX_COMPILER_ID:MSVC>,/O2,-O2>>)
