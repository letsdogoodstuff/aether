# Text and menus: trees, layout and text, without a GPU.
aether_test(ui_tests ui/ui_test.cpp)
target_link_libraries(ui_tests PRIVATE aether_ui)
target_compile_definitions(ui_tests PRIVATE AETHER_UI_FONT="${PROJECT_SOURCE_DIR}/engine/ui/fonts/NotoSans-Regular.ttf")
