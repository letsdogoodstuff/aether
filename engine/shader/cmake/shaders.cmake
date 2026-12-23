# aether_add_shaders(<target> OUTPUT_DIR <dir> SOURCES <file.slang>...)
# Compiles each file into <dir>/<name>.shader with a prebuilt metallib. <target> is a custom target to depend on.
function(aether_add_shaders target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "OUTPUT_DIR" "SOURCES")
  set(outputs)
  foreach(source IN LISTS arg_SOURCES)
    get_filename_component(source ${source} ABSOLUTE)
    get_filename_component(name ${source} NAME_WE)
    set(output ${arg_OUTPUT_DIR}/${name}.shader)
    add_custom_command(OUTPUT ${output}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${arg_OUTPUT_DIR}
      COMMAND aether_shaderc ${source} -o ${output} --depfile ${output}.d
      DEPENDS aether_shaderc ${source}
      DEPFILE ${output}.d
      COMMENT "Compiling shader ${name}"
      VERBATIM)
    list(APPEND outputs ${output})
  endforeach()
  add_custom_target(${target} DEPENDS ${outputs})
endfunction()
