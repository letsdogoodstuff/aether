# Text and menus: layout, shaping and font files. Each from its release, pinned by SHA-256, built from the sources named
# here and nothing else of it (docs/dependencies.md; licence texts in docs/licenses).
function(aether_fetch_release name url sha256)
  FetchContent_Declare(${name}
    URL ${url}
    URL_HASH SHA256=${sha256}
    DOWNLOAD_DIR ${PROJECT_SOURCE_DIR}/.cache/downloads
    DOWNLOAD_EXTRACT_TIMESTAMP OFF
    SOURCE_SUBDIR aether-does-not-add-this)
  FetchContent_MakeAvailable(${name})
  set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

# Yoga 3.2.1, MIT: flexbox layout.
aether_fetch(yoga facebook/yoga 042f5013152eb81c1552dec945b88f7b95ca350f
  4742f41722a16f181e3da37abf943390db1e928f00f26402cb154662ae7f110f)
file(GLOB_RECURSE yoga_sources CONFIGURE_DEPENDS ${yoga_SOURCE_DIR}/yoga/*.cpp)
add_library(aether_yoga STATIC ${yoga_sources})
target_include_directories(aether_yoga SYSTEM PUBLIC ${yoga_SOURCE_DIR})
target_compile_options(aether_yoga PRIVATE -w)

# FreeType 2.15.0, FreeType License: reads font files. TrueType and CFF outlines and the smooth renderer; no zlib, PNG,
# Brotli, bitmap or Type 1 formats.
aether_fetch_release(freetype https://download.savannah.gnu.org/releases/freetype/freetype-2.15.0.tar.xz
  93cd47eb719c325107f2d3cf087d06299e944c3b48a40b55537302304dea1dd5)
set(freetype_sources
  base/ftsystem base/ftinit base/ftdebug base/ftbase base/ftbbox base/ftglyph base/ftbitmap
  sfnt/sfnt truetype/truetype cff/cff psaux/psaux psnames/psnames pshinter/pshinter smooth/smooth)
list(TRANSFORM freetype_sources PREPEND ${freetype_SOURCE_DIR}/src/)
list(TRANSFORM freetype_sources APPEND .c)
add_library(aether_freetype STATIC ${freetype_sources})
target_include_directories(aether_freetype SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/freetype-config ${freetype_SOURCE_DIR}/include)
target_compile_definitions(aether_freetype PUBLIC FT_CONFIG_MODULES_H=<aether_ftmodule.h> FT_CONFIG_OPTIONS_H=<aether_ftoption.h>
  PRIVATE FT2_BUILD_LIBRARY)
target_compile_options(aether_freetype PRIVATE -w)

# HarfBuzz 15.2.0, "Old MIT": shaping. Its one-file build, lean: no variable fonts, vertical text or legacy tables.
aether_fetch_release(harfbuzz https://github.com/harfbuzz/harfbuzz/releases/download/15.2.0/harfbuzz-15.2.0.tar.xz
  e2ec49090744383cdbe7df808c1cedaafba06a97be8dc4211fe546ba585f12cb)
add_library(aether_harfbuzz STATIC ${harfbuzz_SOURCE_DIR}/src/harfbuzz.cc)
target_include_directories(aether_harfbuzz SYSTEM PUBLIC ${harfbuzz_SOURCE_DIR}/src)
target_compile_definitions(aether_harfbuzz PRIVATE HB_LEAN)
target_compile_options(aether_harfbuzz PRIVATE -w $<IF:$<BOOL:${WIN32}>,/EHs-c-;/GR-,-fno-exceptions;-fno-rtti>)
