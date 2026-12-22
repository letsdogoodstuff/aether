add_library(aether_core STATIC
  src/error.cpp src/id.cpp src/jobs.cpp src/json.cpp src/log.cpp src/math.cpp)
target_include_directories(aether_core PUBLIC include)
target_link_libraries(aether_core PRIVATE aether_warnings aether_yyjson)
