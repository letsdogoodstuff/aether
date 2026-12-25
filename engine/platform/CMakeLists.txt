# What differs between systems is behind the small functions of include/aether/platform; one folder has them for each kind of system.
if(WIN32)
  set(system windows)
else()
  set(system posix)
endif()
add_library(aether_platform STATIC src/guard_shared.cpp src/pages.cpp src/paths.cpp
  src/${system}/files.cpp src/${system}/guard.cpp src/${system}/library.cpp src/${system}/locks.cpp src/${system}/map.cpp src/${system}/names.cpp src/${system}/process.cpp src/${system}/sockets.cpp)
target_include_directories(aether_platform PUBLIC include)
target_link_libraries(aether_platform PUBLIC aether_core PRIVATE aether_warnings)
if(WIN32)
  target_link_libraries(aether_platform PRIVATE ws2_32 iphlpapi winmm shell32 ole32 advapi32 dbghelp)
endif()
