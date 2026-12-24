include(dependencies.cmake)

# Windows and input, on SDL. Knows nothing of scenes, so the Player can use it.
add_library(aether_window STATIC src/window.cpp)
target_include_directories(aether_window PUBLIC include)
target_link_libraries(aether_window PUBLIC aether_core PRIVATE SDL3::SDL3 aether_warnings)
if(APPLE)
  target_sources(aether_window PRIVATE src/cocoa.mm)
  target_compile_options(aether_window PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(aether_window PRIVATE "-framework AppKit")
else()
  target_sources(aether_window PRIVATE src/win32.cpp)
endif()

# Shows a scene that changes: pacing, fly camera, recording. Development only.
add_library(aether_viewer STATIC src/fly_camera.cpp src/pace.cpp src/viewer.cpp)
target_include_directories(aether_viewer PUBLIC include)
target_link_libraries(aether_viewer PUBLIC aether_window aether_render PRIVATE aether_video aether_input aether_ui aether_platform aether_warnings)
