# miniaudio 0.11.26, public domain or MIT-0: decoding and the device. Its package also brings stb_vorbis 1.22 (public
# domain or MIT) for ogg. Pinned like cmake/dependencies.cmake. Its engine, node graph and resource manager are left out.
aether_fetch(miniaudio mackron/miniaudio 877ea4a7c2601c7b0f2a44e83dfac42e6470fea6
  b142cefa199ec27cfe77c5da7514d4a82fdc208444dd0abef947efeada14b60d)
add_library(aether_miniaudio STATIC ${miniaudio_SOURCE_DIR}/miniaudio.c ${miniaudio_SOURCE_DIR}/extras/stb_vorbis.c)
target_include_directories(aether_miniaudio SYSTEM PUBLIC ${miniaudio_SOURCE_DIR})
target_compile_definitions(aether_miniaudio PUBLIC MA_NO_ENCODING MA_NO_GENERATION MA_NO_RESOURCE_MANAGER MA_NO_NODE_GRAPH MA_NO_ENGINE)
target_compile_options(aether_miniaudio PRIVATE -w)
