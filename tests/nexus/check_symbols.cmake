# Fails if PROBE, a program or the linker's map of one, contains command server symbols. SERVER is the control: it must contain them,
# or the check itself is broken.
foreach(binary PROBE SERVER)
  if(${${binary}} MATCHES "[.]map$")  # Windows programs carry no symbols, but the linker lists them
    file(READ ${${binary}} symbols)
  else()
    execute_process(COMMAND nm ${${binary}} OUTPUT_VARIABLE symbols RESULT_VARIABLE failed)
    if(failed)
      message(FATAL_ERROR "nm failed on ${${binary}}")
    endif()
  endif()
  # Mangled names of aether::nexus and aether::mcp.
  string(REGEX MATCH "_ZN[K]?6aether(5nexus|3mcp)|@(nexus|mcp)@aether@@" found_${binary} "${symbols}")
endforeach()
if(found_PROBE)
  message(FATAL_ERROR "the runtime modules contain command server symbols")
endif()
if(NOT found_SERVER)
  message(FATAL_ERROR "the control binary shows no command server symbols; the pattern is wrong")
endif()
