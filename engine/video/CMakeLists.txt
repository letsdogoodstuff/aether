# Video files. Development only.
if(APPLE)
  add_library(aether_video STATIC src/video_writer_macos.mm)
  target_compile_options(aether_video PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(aether_video PRIVATE "-framework Foundation" "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework VideoToolbox")
elseif(WIN32)
  add_library(aether_video STATIC src/colors_windows.cpp src/video_writer_windows.cpp)
  # Names only. The libraries themselves are looked up when they are needed: src/media_foundation.h.
  target_link_libraries(aether_video PRIVATE mfuuid ole32)
else()
  add_library(aether_video STATIC src/video_writer_none.cpp)
endif()
target_include_directories(aether_video PUBLIC include)
target_link_libraries(aether_video PUBLIC aether_core PRIVATE aether_warnings)
