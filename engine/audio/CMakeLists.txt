include(dependencies.cmake)

add_library(aether_audio STATIC src/builtin.cpp src/clip.cpp src/mixer.cpp src/sound.cpp)
target_include_directories(aether_audio PUBLIC include)
target_link_libraries(aether_audio PUBLIC aether_scene PRIVATE aether_miniaudio aether_warnings)
