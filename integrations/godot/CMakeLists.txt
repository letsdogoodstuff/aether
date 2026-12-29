# Aether as an add-on for Godot on macOS. A test, not a module of the engine; built with -DAETHER_GODOT=<folder of godot-cpp, built>.
add_library(aether_godot SHARED aether_godot.mm)
target_include_directories(aether_godot SYSTEM PRIVATE ${AETHER_GODOT}/include ${AETHER_GODOT}/gdextension ${AETHER_GODOT}/build/gen/include)
target_compile_options(aether_godot PRIVATE -fobjc-arc -Wno-sign-conversion)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  # Keep useful check locations without baking the builder's home directory
  # into Godot's error strings. godot-cpp can be outside this checkout.
  target_compile_options(aether_godot PRIVATE
    "-ffile-prefix-map=${PROJECT_SOURCE_DIR}=." "-ffile-prefix-map=${AETHER_GODOT}=godot-cpp")
endif()
target_link_libraries(aether_godot PRIVATE aether_render aether_assets ${AETHER_GODOT_LIBRARY} "-framework Foundation" "-framework Metal" "-Wl,-exported_symbol,_aether_godot_init" "-Wl,-dead_strip")
set_target_properties(aether_godot PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/godot)
add_dependencies(aether_godot aether_render_shaders)
# A shared build can also contain Player, Unity or test-only shader packages.
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/godot/packages.txt"
     CONTENT "$<JOIN:$<TARGET_PROPERTY:aether_render_shaders,AETHER_PACKAGES>,\n>\n")
