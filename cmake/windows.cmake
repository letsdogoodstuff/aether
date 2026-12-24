# What every program and library of ours needs on Windows. The compiler is clang-cl of Visual Studio, with its headers, its runtime
# and its linker: the front end is the one we use on macOS, and MSVC lacks the structured binding packs of aether/rhi/host_layout.h.
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS 21)
  message(FATAL_ERROR "Aether needs clang-cl 21 or newer on Windows, not ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}: "
    "run cmake from C:/aether/env.ps1, or install the component VC.Llvm.Clang of Visual Studio 2026")
endif()

# x86-64-v3, which not every PC has: docs/architecture/overview.md, "Windows". Its fused multiply-add is what arm64 has too, so the
# compiler contracts the same expressions on both.
add_compile_options(/arch:AVX2)
# Undoes that for a file which runs before the C++ library starts, and so has no use for its guard of the stack either.
set(AETHER_ANY_PROCESSOR /clang:-march=x86-64 /GS-)
# The sources are UTF-8, and the library's own functions are used where Microsoft proposes others.
add_compile_options(/utf-8)
add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS _USE_MATH_DEFINES NOMINMAX WIN32_LEAN_AND_MEAN)

# Windows looks for DLLs beside the program that needs them, so all programs are in one folder, and the DLLs are there once.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Paths and arguments in UTF-8 (so that std::filesystem::path::string() is what goes into JSON), paths of any length, and as much
# stack for the main thread as on macOS, which has 8 MB; the usual 1 MB is less than scripts and the JSON reader may use.
#
# Its first code says what is missing on a processor without the instructions above. That file alone is built for any of them.
function(aether_windows_program target)
  add_library(aether_processor STATIC ${PROJECT_SOURCE_DIR}/cmake/processor.cpp)
  target_compile_options(aether_processor PRIVATE ${AETHER_ANY_PROCESSOR})
  target_link_libraries(${target} INTERFACE "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:aether_processor>")
  target_link_options(${target} INTERFACE "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:/ENTRY:aether_start>")
  target_sources(${target} INTERFACE
    "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:${PROJECT_SOURCE_DIR}/cmake/aether.manifest>")
  target_link_options(${target} INTERFACE /STACK:8388608)
endfunction()
