# QuickJS (quickjs-ng 0.18.0, MIT) runs game scripts, everywhere: no JIT. Only the language itself is built: quickjs-libc,
# which has the file and process functions, is left out, so a script can reach nothing but what the engine hands it.
# The patch is what holds a script to its limits. Its hash names the folder the sources are fetched into, and a change of
# the file makes the next build configure anew: a changed patch is applied to untouched sources without anybody's help.
set(quickjs_patch ${CMAKE_CURRENT_LIST_DIR}/quickjs-limits.patch)
file(SHA256 ${quickjs_patch} quickjs_patch_sha256)
string(SUBSTRING ${quickjs_patch_sha256} 0 12 quickjs_patch_sha256)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${quickjs_patch})
aether_fetch(quickjs quickjs-ng/quickjs d7215b0ad3fc2c562e8317fd9bca058fd4863804
  a49defe70cbcae9226d9fac025af116e87ebae2440dcff1ca3c80b79e1cdef0b
  SOURCE_DIR ${FETCHCONTENT_BASE_DIR}/quickjs-src-${quickjs_patch_sha256}
  PATCH_COMMAND ${CMAKE_COMMAND} -DPATCH=${quickjs_patch} -P ${CMAKE_CURRENT_LIST_DIR}/apply-patch.cmake)
add_library(aether_quickjs STATIC ${quickjs_SOURCE_DIR}/quickjs.c ${quickjs_SOURCE_DIR}/libregexp.c
  ${quickjs_SOURCE_DIR}/libunicode.c ${quickjs_SOURCE_DIR}/dtoa.c)
target_include_directories(aether_quickjs SYSTEM PUBLIC ${quickjs_SOURCE_DIR})
target_compile_definitions(aether_quickjs PRIVATE _GNU_SOURCE)
target_compile_options(aether_quickjs PRIVATE -w)
# Scripts are held to limits of time and stack that are about this code. Not optimised it takes about ten times as long and
# twice the stack, and a debug build refused scripts that a release takes.
if(NOT MSVC)
  target_compile_options(aether_quickjs PRIVATE $<$<CONFIG:Debug>:-O2>)
endif()
set_target_properties(aether_quickjs PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)

# TypeScript 5.9.3 and ts-blank-space 0.10.1 (both Apache-2.0): JavaScript that the engine runs inside QuickJS to check
# scripts and to take their types off. Development only, and no Node anywhere. Nothing of them is compiled.
function(aether_fetch_npm name version sha256)
  FetchContent_Declare(${name}
    URL https://registry.npmjs.org/${name}/-/${name}-${version}.tgz
    URL_HASH SHA256=${sha256}
    DOWNLOAD_DIR ${PROJECT_SOURCE_DIR}/.cache/downloads
    DOWNLOAD_EXTRACT_TIMESTAMP OFF
    SOURCE_SUBDIR aether-does-not-add-this)
  FetchContent_MakeAvailable(${name})
  set(${name}_SOURCE_DIR ${${name}_SOURCE_DIR} PARENT_SCOPE)
endfunction()
aether_fetch_npm(typescript 5.9.3 10e108c9cf7d5f2879053dff18515fb405abf2ccef63eaaf017d9c571687a1d3)
aether_fetch_npm(ts-blank-space 0.10.1 82e00aa36ae540ba4235763a39466cde313d187018707a9b08b2212b225a7dee)
