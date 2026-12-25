include(dependencies.cmake)

# Text and menus: a tree of boxes, laid out and measured. Nothing here draws or knows of scenes.
file(READ fonts/NotoSans-Regular.ttf font_hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," font_bytes "${font_hex}")
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/default_font.inc CONTENT "${font_bytes}\n" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/fonts/NotoSans-Regular.ttf)

add_library(aether_ui STATIC src/tree.cpp src/text.cpp src/layout.cpp src/paint.cpp src/edit.cpp src/focus.cpp)
target_include_directories(aether_ui PUBLIC include PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(aether_ui PUBLIC aether_core PRIVATE aether_yoga aether_freetype aether_harfbuzz aether_warnings)

# The data that a renderer draws (overlay.h): headers only, so that it does not take in layout or fonts.
add_library(aether_ui_overlay INTERFACE)
target_include_directories(aether_ui_overlay INTERFACE include)
