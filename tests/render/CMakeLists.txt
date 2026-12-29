# GPU tests, with the checks of the graphics system. AETHER_UPDATE_REFERENCES=1 rewrites the stored pictures: look at them afterwards.
if(APPLE)
  find_package(ZLIB REQUIRED)  # the tests read PNG and EXR files with it; elsewhere it is the one of engine/render
endif()
add_executable(render_tests ../support/main.cpp gpu.cpp scenes.cpp look_test.cpp sky_test.cpp cloud_test.cpp light_test.cpp geometry_test.cpp image_test.cpp live_test.cpp radiance_test.cpp openness_test.cpp occlusion_test.cpp asset_test.cpp tone_test.cpp lens_test.cpp air_test.cpp reflection_test.cpp upscale_test.cpp shadow_cost_test.cpp lamp_memory_test.cpp figure_test.cpp glass_test.cpp flow_test.cpp mist_test.cpp specks_test.cpp overlay_test.cpp ready_test.cpp reference_view_test.cpp water_light_test.cpp lamp_pattern_test.cpp cloud_shadow_test.cpp lod_test.cpp light_visible_test.cpp unlit_test.cpp)
target_include_directories(render_tests PRIVATE ../support ${PROJECT_SOURCE_DIR}/engine/render/src ${PROJECT_SOURCE_DIR}/engine/nexus/src ${PROJECT_SOURCE_DIR}/benchmarks/unreal)  # lens_test.cpp tests lens.h alone, reflection_test.cpp needs ray_scene.h, ready_test.cpp export_platform.h, and reference_view_test.cpp reference_request.h
target_compile_definitions(render_tests PRIVATE AETHER_SHADER_DIR="${AETHER_SHADER_DIR}" AETHER_TEST_SHADER_DIR="${CMAKE_CURRENT_BINARY_DIR}" AETHER_TEST_OUTPUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/output"
  AETHER_TEST_REFERENCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/references"
  AETHER_PACKAGES="$<JOIN:$<TARGET_PROPERTY:aether_render_shaders,AETHER_PACKAGES>,|>" AETHER_PLAYER="$<$<TARGET_EXISTS:aether_player>:$<TARGET_FILE:aether_player>>")
target_link_libraries(render_tests PRIVATE aether_rhi_testing aether_nexus aether_shader_pipelines aether_capture aether_render aether_ui aether_reference aether_rt_scene aether_realtime_gi aether_shader_package aether_assets aether_stb aether_platform aether_doctest aether_test_system aether_warnings ZLIB::ZLIB)
if(APPLE)
  target_sources(render_tests PRIVATE ../rhi/metalfx.mm)
  target_link_libraries(render_tests PRIVATE "-framework Foundation" "-framework Metal" "-framework MetalFX")
  target_compile_options(render_tests PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
endif()
# What lens_test.cpp compares with; not among the engine's shaders.
set(plain_display ${CMAKE_CURRENT_BINARY_DIR}/plain_display.shader)
add_custom_command(OUTPUT ${plain_display}
  COMMAND aether_shaderc ${CMAKE_CURRENT_SOURCE_DIR}/plain_display.slang -o ${plain_display} --depfile ${plain_display}.d -I ${PROJECT_SOURCE_DIR}/shaders
  DEPENDS aether_shaderc plain_display.slang
  DEPFILE ${plain_display}.d
  COMMENT "Compiling shader plain_display"
  VERBATIM)
# What lamp_memory_test.cpp compares with: direct light that asks for every lamp in every pixel, and one that never looks for what is new. Both in
# both forms that the renderer loads.
set(lamp_shaders)
foreach(kind "every_lamp EVERY_LAMP=1" "never_looks NEVER_LOOKS=1")
  separate_arguments(kind)
  list(GET kind 0 folder)
  list(GET kind 1 define)
  foreach(form direct_rays "direct_rays_plain -D PLAIN_DIRECT_LIGHTS=1")
    separate_arguments(form)
    list(POP_FRONT form name)
    set(output ${CMAKE_CURRENT_BINARY_DIR}/lamp_memory/${folder}/${name}.shader)
    add_custom_command(OUTPUT ${output}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/lamp_memory/${folder}
      COMMAND aether_shaderc ${PROJECT_SOURCE_DIR}/shaders/direct_rays.slang -o ${output} --depfile ${output}.d ${form} -D ${define}
        -I ${PROJECT_SOURCE_DIR}/shaders/radiance/rt_scene -I ${PROJECT_SOURCE_DIR}/shaders
      DEPENDS aether_shaderc ${PROJECT_SOURCE_DIR}/shaders/direct_rays.slang
      DEPFILE ${output}.d
      COMMENT "Compiling shader ${name} as ${folder} for the tests"
      VERBATIM)
    list(APPEND lamp_shaders ${output})
  endforeach()
endforeach()
# And the ways to the screen on which direct light comes alone, each picture as it was drawn.
foreach(kind "resolve ONLY_DIRECT=1" "temporal ONLY_NEWEST=1")
  separate_arguments(kind)
  list(GET kind 0 name)
  list(GET kind 1 define)
  set(output ${CMAKE_CURRENT_BINARY_DIR}/lamp_memory/alone/${name}.shader)
  add_custom_command(OUTPUT ${output}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/lamp_memory/alone
    COMMAND aether_shaderc ${PROJECT_SOURCE_DIR}/shaders/${name}.slang -o ${output} --depfile ${output}.d -D ${define} -I ${PROJECT_SOURCE_DIR}/shaders
    DEPENDS aether_shaderc ${PROJECT_SOURCE_DIR}/shaders/${name}.slang
    DEPFILE ${output}.d
    COMMENT "Compiling shader ${name} for direct light alone, for the tests"
    VERBATIM)
  list(APPEND lamp_shaders ${output})
endforeach()
# What reflection_test.cpp compares with.
set(path_trace ${CMAKE_CURRENT_BINARY_DIR}/path_trace.shader)
add_custom_command(OUTPUT ${path_trace}
  COMMAND aether_shaderc ${PROJECT_SOURCE_DIR}/shaders/radiance/reference/path_trace.slang -o ${path_trace} --depfile ${path_trace}.d
    -I ${PROJECT_SOURCE_DIR}/shaders/radiance/rt_scene -I ${PROJECT_SOURCE_DIR}/shaders --msl
  DEPENDS aether_shaderc ${PROJECT_SOURCE_DIR}/shaders/radiance/reference/path_trace.slang
  DEPFILE ${path_trace}.d
  COMMENT "Compiling shader path_trace"
  VERBATIM)
# Threads that openness_test.cpp lets loose on the cells of openness.slang.
set(openness_crowd ${CMAKE_CURRENT_BINARY_DIR}/openness_crowd.shader)
add_custom_command(OUTPUT ${openness_crowd}
  COMMAND aether_shaderc ${CMAKE_CURRENT_SOURCE_DIR}/openness_crowd.slang -o ${openness_crowd} --depfile ${openness_crowd}.d
    -I ${PROJECT_SOURCE_DIR}/shaders/radiance/rt_scene -I ${PROJECT_SOURCE_DIR}/shaders --msl
  DEPENDS aether_shaderc openness_crowd.slang
  DEPFILE ${openness_crowd}.d
  COMMENT "Compiling shader openness_crowd"
  VERBATIM)
# Where specks fly, for specks_test.cpp.
set(specks_flight ${CMAKE_CURRENT_BINARY_DIR}/specks_flight.shader)
add_custom_command(OUTPUT ${specks_flight}
  COMMAND aether_shaderc ${CMAKE_CURRENT_SOURCE_DIR}/specks_flight.slang -o ${specks_flight} --depfile ${specks_flight}.d
    -I ${PROJECT_SOURCE_DIR}/shaders/radiance/rt_scene -I ${PROJECT_SOURCE_DIR}/shaders --msl
  DEPENDS aether_shaderc specks_flight.slang
  DEPFILE ${specks_flight}.d
  COMMENT "Compiling shader specks_flight"
  VERBATIM)
add_custom_target(render_test_shaders DEPENDS ${plain_display} ${path_trace} ${openness_crowd} ${specks_flight} ${lamp_shaders})
set_property(TARGET render_test_shaders PROPERTY AETHER_PACKAGES ${plain_display} ${path_trace} ${openness_crowd} ${specks_flight})
add_dependencies(render_tests render_test_shaders)
if(TARGET aether_player)
  add_dependencies(render_tests aether_player)
endif()
foreach(group sky cloud cloud_shadow light lamp_pattern geometry image live radiance openness occlusion asset tone lens air reflection upscale shadow_cost lamp_memory figure glass flow mist specks overlay ready reference_view lod light_visible unlit)
  add_test(NAME render.${group} COMMAND render_tests --source-file=*${group}_test.cpp)
  set_tests_properties(render.${group} PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")
endforeach()

# Built everywhere so it cannot rot; run by hand on a release build.
add_executable(figure_cost_bench ../support/main.cpp figure_bench.cpp gpu.cpp)
target_include_directories(figure_cost_bench PRIVATE ../support ${PROJECT_SOURCE_DIR}/engine/render/src)
target_compile_definitions(figure_cost_bench PRIVATE AETHER_SHADER_DIR="${AETHER_SHADER_DIR}" AETHER_TEST_OUTPUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/output"
  AETHER_TEST_REFERENCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/references")
target_link_libraries(figure_cost_bench PRIVATE aether_animation aether_assets aether_stb aether_capture aether_render aether_platform aether_doctest aether_test_system aether_warnings ZLIB::ZLIB)

# Through the real bridge and engine processes.
add_executable(render_bridge_tests ../support/main.cpp bridge_test.cpp)
target_include_directories(render_bridge_tests PRIVATE ../support)
target_compile_definitions(render_bridge_tests PRIVATE AETHER_EXE="$<TARGET_FILE:aether>")
target_link_libraries(render_bridge_tests PRIVATE aether_nexus aether_protocol aether_mcp aether_doctest aether_test_system aether_warnings)
add_dependencies(render_bridge_tests aether)
add_test(NAME render.bridge COMMAND render_bridge_tests)
set_tests_properties(render.bridge PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")  # the engine that it starts has it too

# Fails when the look without settings changes. AETHER_UPDATE_REFERENCES=1 stores new pictures: look at them first.
add_executable(render_default_look_tests ../support/main.cpp default_look_test.cpp gpu.cpp)
target_include_directories(render_default_look_tests PRIVATE ../support)
target_compile_definitions(render_default_look_tests PRIVATE AETHER_EXE="$<TARGET_FILE:aether>" AETHER_SHADER_DIR="${AETHER_SHADER_DIR}"
  AETHER_TEST_OUTPUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/output" AETHER_TEST_REFERENCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/references")
target_link_libraries(render_default_look_tests PRIVATE aether_nexus aether_protocol aether_capture aether_render aether_platform aether_doctest aether_test_system aether_warnings ZLIB::ZLIB)
add_dependencies(render_default_look_tests aether)
add_test(NAME render.default_look COMMAND render_default_look_tests)
set_tests_properties(render.default_look PROPERTIES LABELS gpu RESOURCE_LOCK gpu ENVIRONMENT "${gpu_layer}")
