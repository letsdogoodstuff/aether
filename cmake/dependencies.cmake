# Pinned by commit and SHA-256 (docs/adr/0001-dependencies.md). Each project's own CMake is skipped
# (SOURCE_SUBDIR points nowhere) and we declare the targets, so their options and warnings stay out of ours.
include(FetchContent)

function(aether_fetch name repo commit sha256)
  FetchContent_Declare(${name}
    URL https://github.com/${repo}/archive/${commit}.tar.gz
    URL_HASH SHA256=${sha256}
    DOWNLOAD_DIR ${PROJECT_SOURCE_DIR}/.cache/downloads
    DOWNLOAD_NAME ${name}-${commit}.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP OFF
    SOURCE_SUBDIR aether-does-not-add-this
    ${ARGN})
  FetchContent_MakeAvailable(${name})
  set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

# EnTT 4.0.0, MIT
aether_fetch(entt skypjack/entt 85c6bba014049b5de8fad49d25424df2f1f6a8c1
  1160aaa50e9f28dc0e250079d6bc507e1566a9ee6db5f4f968a29d357ef17a00)
add_library(aether_entt INTERFACE)
target_include_directories(aether_entt SYSTEM INTERFACE ${entt_SOURCE_DIR}/single_include)

# yyjson 0.13.0, MIT
aether_fetch(yyjson ibireme/yyjson 6447536015f3d600f3d65323b10976103b337ca7
  13d53411c9d818836a2dc0b3f4be40c34ee4e0fcd21ff903e0aebbfd52e9e08d)
add_library(aether_yyjson STATIC ${yyjson_SOURCE_DIR}/src/yyjson.c)
target_include_directories(aether_yyjson SYSTEM PUBLIC ${yyjson_SOURCE_DIR}/src)

# doctest 2.5.3, MIT (tests only)
aether_fetch(doctest doctest/doctest 2d0a9359a60c51affe2a9bebb1be1dca47868151
  e64542c4ea68e9f381ccf6eae924cfdd652567c87c142d76fe92644fb4608149)
add_library(aether_doctest INTERFACE)
target_include_directories(aether_doctest SYSTEM INTERFACE ${doctest_SOURCE_DIR})
if(WIN32)  # what doctest does by itself with the library and the compiler of macOS; else two checks in one line share a name
  target_compile_definitions(aether_doctest INTERFACE DOCTEST_CONFIG_USE_STD_HEADERS DOCTEST_COUNTER=__COUNTER__)
endif()
