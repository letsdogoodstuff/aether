# Applies PATCH in the current directory, which holds the sources as they were fetched, once: a second run finds it there
# and leaves the files alone. No fuzz: a hunk whose surroundings differ was made against another source.
find_program(PATCH_PROGRAM patch HINTS "$ENV{ProgramFiles}/Git/usr/bin" REQUIRED)  # on Windows the one that comes with Git
execute_process(COMMAND ${PATCH_PROGRAM} -p1 -R --dry-run -f -s -F 0 -i ${PATCH} RESULT_VARIABLE absent OUTPUT_QUIET ERROR_QUIET)
if(NOT absent EQUAL 0)
  execute_process(COMMAND ${PATCH_PROGRAM} -p1 -N -f -F 0 -i ${PATCH} RESULT_VARIABLE failed)
  if(failed)
    message(FATAL_ERROR "${PATCH} does not apply to the sources fetched for it: it has to be made against them as fetched.")
  endif()
endif()
