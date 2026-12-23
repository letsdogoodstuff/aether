# Third-party code of the import step, pinned like cmake/dependencies.cmake (commit or release file plus
# SHA-256). Included from engine/assets so that only modules that import pay for it.

# meshoptimizer 1.3, MIT
aether_fetch(meshoptimizer zeux/meshoptimizer 9e1f07b159d3cb777f1c67ed31fc11fd117986f4
  e753b45fbc410031bd69cb278180ae31fa0d5430d0c3e662e3a3b100467ce0b3)
# MikkTSpace (no releases), zlib-style notice in mikktspace.h
aether_fetch(mikktspace mmikk/MikkTSpace 3e895b49d05ea07e4c2133156cfa94369e19e409
  aeba65ddee85a679133d510d71d00b108f603752f90b15b9ecf7777033f6e351)
# stb_image 2.34, public domain or MIT
aether_fetch(stb nothings/stb 21866938dc8288aec83f31bb02e655a0d3847cd7
  53acae7521c3456309e5ca44a738819040e2c458b1a8e808d2950abbea5e146c)
# bc7enc_rdo (no releases), MIT or public domain: BC7 and BC5 encoding and decoding
aether_fetch(bc7enc richgel999/bc7enc_rdo b9438627eef73a1157e84201b6fa6eb2ffd6d9f0
  bbb33d1dbb6178a3a2c044956c3cc0b8ea9fc2f2903824379dd86f87d53b64c6)
# fastgltf 1.0.3, MIT
aether_fetch(fastgltf spnda/fastgltf 9a4233aec7d4f275fe7d56c5ed91c57ff605a007
  935360f935ce984fbf5914e7f8e3828183e5494080832fcbc19e486cb5bb8ece)

# fastgltf's own dependencies, at the versions and hashes its build would download.
function(aether_release_file repo tag file sha256)
  set(destination ${PROJECT_SOURCE_DIR}/.cache/downloads/${tag}-${file})
  file(DOWNLOAD https://github.com/${repo}/releases/download/${tag}/${file} ${destination}
    EXPECTED_HASH SHA256=${sha256} TLS_VERIFY ON)
  string(REGEX REPLACE "\\..*$" "" stem ${file})
  configure_file(${destination} ${CMAKE_CURRENT_BINARY_DIR}/${stem}/${file} COPYONLY)
endfunction()

# simdjson 5.3.0, Apache-2.0 OR MIT
aether_release_file(simdjson/simdjson v5.3.0 simdjson.h
  d2a524c7614cb841b7d4d64576990c7adebc7075fa2ca46b7da2e3390e32f48d)
aether_release_file(simdjson/simdjson v5.3.0 simdjson.cpp
  dc1fbb68da44d1886e2c44451650f2082e7afca2f504f1bdffbef3d0634c71bf)
# simdutf 9.3.3, Apache-2.0 OR MIT
aether_release_file(simdutf/simdutf v9.3.3 simdutf.h
  90d39faf26030d18a6caec00b34a09ca4855804e7c2a9d59bf93d5d506347486)
aether_release_file(simdutf/simdutf v9.3.3 simdutf.cpp
  566033aa28edfaaa12aff8dfcfc720bc0dea0af1c0a0462bbd903c4cba1814b7)

set(json_dir ${CMAKE_CURRENT_BINARY_DIR}/simdjson)
set(utf_dir ${CMAKE_CURRENT_BINARY_DIR}/simdutf)
set(gltf_src ${fastgltf_SOURCE_DIR}/src)
add_library(aether_fastgltf STATIC ${gltf_src}/base64.cpp ${gltf_src}/crc32.cpp ${gltf_src}/io.cpp
  ${gltf_src}/parser.cpp ${gltf_src}/uri.cpp
  ${gltf_src}/validate.cpp ${json_dir}/simdjson.cpp ${utf_dir}/simdutf.cpp)
target_include_directories(aether_fastgltf SYSTEM PUBLIC ${fastgltf_SOURCE_DIR}/include ${json_dir} ${utf_dir})
target_compile_definitions(aether_fastgltf PUBLIC FASTGLTF_USE_64BIT_FLOAT=0
  SIMDUTF_FEATURE_BASE64=1 SIMDUTF_FEATURE_DETECT_ENCODING=0 SIMDUTF_FEATURE_ASCII=0 SIMDUTF_FEATURE_LATIN1=0
  SIMDUTF_FEATURE_UTF8=0 SIMDUTF_FEATURE_UTF16=0 SIMDUTF_FEATURE_UTF32=0)

# Third-party code is optimised even in debug builds: debug imports would otherwise dominate test time.
set(mo ${meshoptimizer_SOURCE_DIR}/src)
add_library(aether_meshoptimizer STATIC
  ${mo}/allocator.cpp ${mo}/clusterizer.cpp ${mo}/indexgenerator.cpp ${mo}/overdrawoptimizer.cpp
  ${mo}/simplifier.cpp ${mo}/vcacheoptimizer.cpp ${mo}/vfetchoptimizer.cpp ${mo}/meshletutils.cpp)
target_include_directories(aether_meshoptimizer SYSTEM PUBLIC ${mo})
# Altered copy, for two cases of undefined behaviour that UBSan stops at: a 32-bit value shifted by 32 when
# the sort seed is a multiple of 32, and NaN converted to int when every position shares a coordinate (0/0
# in the grid hash). Both replacements give the value arm64 produced anyway.
file(READ ${mikktspace_SOURCE_DIR}/mikktspace.c mikk)
string(REPLACE "(uSeed>>(32-t))" "(uSeed>>((32-t)&31))" mikk_fixed "${mikk}")
if(mikk_fixed STREQUAL mikk)
  message(FATAL_ERROR "the MikkTSpace shift fix no longer applies")
endif()
string(REPLACE "const int iIndex = (int)fIndex;" "const int iIndex = fIndex == fIndex ? (int)fIndex : 0;"
  mikk_fixed2 "${mikk_fixed}")
if(mikk_fixed2 STREQUAL mikk_fixed)
  message(FATAL_ERROR "the MikkTSpace NaN fix no longer applies")
endif()
set(mikk_fixed "${mikk_fixed2}")
# Its working arrays grow with the mesh: give them the large-buffer allocator (aether/platform/pages.h).
string(REPLACE "#include \"mikktspace.h\"" "#include \"mikktspace.h\"
void* aether_large_malloc(size_t);
void aether_large_free(void*);
#define malloc aether_large_malloc
#define free aether_large_free" mikk_fixed3 "${mikk_fixed}")
if(mikk_fixed3 STREQUAL mikk_fixed)
  message(FATAL_ERROR "the MikkTSpace allocator change no longer applies")
endif()
set(mikk_fixed "${mikk_fixed3}")
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/mikktspace_fixed.c
  CONTENT "/* Altered from mikktspace.c by Aether: see engine/assets/dependencies.cmake. */\n@mikk_fixed@" @ONLY)
add_library(aether_mikktspace STATIC ${CMAKE_CURRENT_BINARY_DIR}/mikktspace_fixed.c)
target_include_directories(aether_mikktspace SYSTEM PUBLIC ${mikktspace_SOURCE_DIR})
target_link_libraries(aether_mikktspace PRIVATE aether_platform)
add_library(aether_bc7enc STATIC
  ${bc7enc_SOURCE_DIR}/bc7enc.cpp ${bc7enc_SOURCE_DIR}/bc7decomp.cpp ${bc7enc_SOURCE_DIR}/rgbcx.cpp)
target_include_directories(aether_bc7enc SYSTEM PUBLIC ${bc7enc_SOURCE_DIR})
# Encoding unoptimised is some ten times slower.
target_compile_options(aether_bc7enc PRIVATE $<$<CONFIG:Debug>:-O2>)
add_library(aether_stb INTERFACE)
target_include_directories(aether_stb SYSTEM INTERFACE ${stb_SOURCE_DIR})
foreach(target aether_fastgltf aether_meshoptimizer aether_mikktspace)
  target_compile_options(${target} PRIVATE $<$<CONFIG:Debug>:-O1>)
endforeach()
