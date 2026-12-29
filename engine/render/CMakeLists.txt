# The renderer: scene snapshots, the fast mode, and captures. Loads compiled shaders, so the Player can link it.
add_library(aether_render STATIC src/mesh.cpp src/levels.cpp src/cloud_map.cpp src/render_scene.cpp src/atmosphere.cpp src/view.cpp src/shadow_views.cpp src/framing.cpp src/camera_path.cpp src/asset_source.cpp src/posed.cpp src/lamp_memory.cpp src/ray_scene.cpp src/reflected.cpp src/lens.cpp src/clouds.cpp src/falls.cpp src/glass_order.cpp src/local_air.cpp src/specks.cpp src/unlit.cpp src/metalfx.cpp src/overlay.cpp src/loading.cpp src/renderer.cpp)
target_include_directories(aether_render PUBLIC include PRIVATE src)
target_link_libraries(aether_render PUBLIC aether_scene aether_terrain aether_rhi aether_shader_package aether_ui_overlay PRIVATE aether_animation aether_assets aether_asset_gpu aether_reflections aether_realtime_gi aether_rt_scene aether_platform aether_warnings)

set(AETHER_SHADER_DIR ${PROJECT_BINARY_DIR}/shaders CACHE INTERNAL "Compiled shader packages")
set(shader_dir ${PROJECT_SOURCE_DIR}/shaders)
set(radiance_dir ${shader_dir}/radiance)
# As aether_add_shaders, with the directories that the shaders of radiance mode import from.
set(packages)
foreach(source brdf_table skin sky_tables sky_light sky_blend aerial gbuffer painted direct_rays direct_maps shadow_map occlusion openness ambient resolve display bloom local_exposure inspect temporal upscale present overlay clouds cloud_sky cloud_noise
        glass_rays glass_maps rt_sky bounced glass_gather local_air_grid specks_draw specks_light unlit unlit_layer)
  list(APPEND packages ${shader_dir}/${source}.slang)
endforeach()
file(GLOB traced_programs CONFIGURE_DEPENDS ${radiance_dir}/realtime/gi_*.slang ${radiance_dir}/reflections/refl*.slang)
foreach(source IN LISTS traced_programs)
  file(STRINGS ${source} entries REGEX "\\[shader\\(")  # the others are only imported
  if(entries)
    list(APPEND packages ${source})
  endif()
endforeach()
# Programs that are compiled twice, because the mere code for something that few scenes have makes them slower: x.shader without it and, for scenes
# that have it, x_wet.shader with all that is in the source. Whoever loads them makes both and chooses for each picture.
set(wet_programs gi_cache_light gi_integrate gi_probes_aim gi_probes_filter gi_probes_place gi_probes_trace refl_gather refl_rough refl_soft refl_trace)
set(outputs)
foreach(source IN LISTS packages)
  get_filename_component(name ${source} NAME_WE)
  set(variants ${name})
  set(without)
  if(name IN_LIST wet_programs)
    list(APPEND variants ${name}_wet)
    set(without -D NO_WATER=1)
  endif()
  # As Metal source: for a precompiled library, aether_shaderc takes warnings about temporaries that Slang generated in
  # these for errors. The cost is that Metal compiles them when radiance mode is first used.
  set(form)
  if(name MATCHES "^(gi|refl)_|^glass_gather$")
    set(form --msl)
  endif()
  foreach(variant IN LISTS variants)
    set(output ${AETHER_SHADER_DIR}/${variant}.shader)
    if(NOT variant STREQUAL name)
      set(without)
    endif()
    add_custom_command(OUTPUT ${output}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${AETHER_SHADER_DIR}
      COMMAND aether_shaderc ${source} -o ${output} --depfile ${output}.d -I ${radiance_dir}/reflections -I ${radiance_dir}/realtime -I ${radiance_dir}/rt_scene -I ${shader_dir} ${form} ${without}
      DEPENDS aether_shaderc ${source}
      DEPFILE ${output}.d
      COMMENT "Compiling shader ${variant}"
      VERBATIM)
    list(APPEND outputs ${output})
  endforeach()
endforeach()
# Direct light with only directional, point and spot sources, without projectors.
foreach(name direct_rays direct_maps)
  set(output ${AETHER_SHADER_DIR}/${name}_plain.shader)
  add_custom_command(OUTPUT ${output}
    COMMAND aether_shaderc ${shader_dir}/${name}.slang -o ${output} --depfile ${output}.d -I ${radiance_dir}/rt_scene -I ${shader_dir} -D PLAIN_DIRECT_LIGHTS=1
    DEPENDS aether_shaderc ${shader_dir}/${name}.slang
    DEPFILE ${output}.d
    COMMENT "Compiling shader ${name}_plain"
    VERBATIM)
  list(APPEND outputs ${output})
endforeach()
add_custom_target(aether_render_shaders DEPENDS ${outputs})
set_property(TARGET aether_render_shaders PROPERTY AETHER_PACKAGES ${outputs})  # for tests/shader/blocks_test.cpp
add_dependencies(aether_render aether_render_shaders)

# Files and statistics of captures; not for the Player.
if(APPLE)
  find_package(ZLIB REQUIRED)  # part of the system
else()  # zlib 1.4, Zlib licence, without its reading and writing of files
  aether_fetch(zlib madler/zlib 99623ef7097352da7993ba614161fd6a311e046e f0d590dd90243a12f551ee13359bf6c634249c55b316fa2b7dbecabe7ae9a904)
  set(sources adler32 compress crc32 deflate infback inffast inflate inftrees trees uncompr zutil)
  list(TRANSFORM sources REPLACE "(.+)" "${zlib_SOURCE_DIR}/\\1.c")
  add_library(aether_zlib STATIC ${sources})
  target_include_directories(aether_zlib SYSTEM PUBLIC ${zlib_SOURCE_DIR})
  target_compile_options(aether_zlib PRIVATE -w)
  add_library(ZLIB::ZLIB ALIAS aether_zlib)
endif()
add_library(aether_capture STATIC src/image.cpp src/service.cpp)
target_include_directories(aether_capture PRIVATE src)
target_link_libraries(aether_capture PUBLIC aether_render PRIVATE ZLIB::ZLIB aether_warnings)
