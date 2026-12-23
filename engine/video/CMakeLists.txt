# Video files; macOS only so far, like the renderer's backend. Development only.
add_library(aether_video STATIC src/video_writer_macos.mm)
target_include_directories(aether_video PUBLIC include)
target_compile_options(aether_video PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
target_link_libraries(aether_video PUBLIC aether_core
  PRIVATE aether_warnings "-framework Foundation" "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework VideoToolbox")
