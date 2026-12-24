# Encodes and decodes with the system's own software: no window, no graphics card.
add_executable(video_tests ../support/main.cpp video_writer_test.cpp
  $<IF:$<PLATFORM_ID:Darwin>,../window/film.mm,$<IF:$<PLATFORM_ID:Windows>,../window/film_windows.cpp,../window/film_none.cpp>> $<$<PLATFORM_ID:Windows>:windows_test.cpp>)
target_include_directories(video_tests PRIVATE ../support .. ../../engine/video/src)
target_compile_options(video_tests PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
target_link_libraries(video_tests PRIVATE aether_video aether_doctest aether_test_system aether_warnings)
if(APPLE)
  target_link_libraries(video_tests PRIVATE "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo")
elseif(WIN32)
  target_link_libraries(video_tests PRIVATE mfplat mfreadwrite mfuuid ole32)
endif()
add_test(NAME video.writer COMMAND video_tests)
