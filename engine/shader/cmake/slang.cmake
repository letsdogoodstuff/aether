# Slang 2026.24.2, Apache-2.0 WITH LLVM-exception. Prebuilt release (docs/adr/0002-shaders-and-rhi.md); a local copy in
# .toolchain wins over the download.
include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/package.cmake)
set(_release https://github.com/shader-slang/slang/releases/download/v2026.24.2/slang-2026.24.2)
if(WIN32)
  aether_package(AETHER_SLANG_DIR NAME slang VERSION 2026.24.2 URL ${_release}-windows-x86_64.zip HAS cmake/slangConfig.cmake
    SHA256 fb138ece3d9d67ecd34006a19cd08e60e089e3bbe2fab6949f6ae7f09bada757)
  # Slang makes HLSL, and Microsoft's compiler DXIL of it. Slang looks for that where the program is.
  aether_package(AETHER_DXC_DIR NAME dxc VERSION 1.10.2611 HAS bin/x64/dxcompiler.dll
    URL https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.10.2611/dxc_2026_11_26.zip
    SHA256 c3a3a2ae487b80907671eb2b141749a875fe316f50de228d1bf20eb96374f113)
  aether_beside_programs(${AETHER_SLANG_DIR}/bin/slang-compiler.dll ${AETHER_DXC_DIR}/bin/x64/dxcompiler.dll ${AETHER_DXC_DIR}/bin/x64/dxil.dll)
else()
  aether_package(AETHER_SLANG_DIR NAME slang VERSION 2026.24.2 URL ${_release}-macos-aarch64.tar.gz HAS lib/cmake/slang/slangConfig.cmake
    SHA256 e32ec16326f23a1fe707d8006c185497f74e85075645ecf87c628d7d7b1f362f)
endif()
set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL ON)  # tests in other directories link it through aether_shader
find_package(slang 2026.24.2 EXACT CONFIG REQUIRED PATHS ${AETHER_SLANG_DIR} NO_DEFAULT_PATH)
