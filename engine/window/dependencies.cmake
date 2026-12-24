# SDL 3.4.22, zlib: windows, input and displays. Pinned like cmake/dependencies.cmake, but built with its own CMake,
# which writes the configuration headers. Only what is needed is built; HIDAPI, which is offered under GPL-3, BSD or its
# original licence, is not, so gamepads come through IOKit and the GameController framework.
set(sdl_options SDL_STATIC ON SDL_SHARED OFF SDL_TEST_LIBRARY OFF SDL_TESTS OFF SDL_EXAMPLES OFF SDL_INSTALL OFF SDL_CCACHE OFF
  SDL_AUDIO OFF SDL_CAMERA OFF SDL_GPU OFF SDL_RENDER OFF SDL_SENSOR OFF SDL_POWER OFF SDL_DIALOG OFF SDL_TRAY OFF SDL_HAPTIC OFF
  SDL_HIDAPI OFF SDL_OPENGL OFF SDL_OPENGLES OFF SDL_VULKAN OFF SDL_OFFSCREEN OFF SDL_JOYSTICK ON SDL_METAL ${APPLE})
while(sdl_options)
  list(POP_FRONT sdl_options name value)
  set(${name} ${value} CACHE BOOL "" FORCE)
endwhile()
FetchContent_Declare(sdl
  URL https://github.com/libsdl-org/SDL/archive/4efb4a0d95e8187a77f2574d197e6843e483c5bf.tar.gz
  URL_HASH SHA256=712c9ca459f1becf42fd141c5544f0ddb88050187430716049ea0c5d2cfb375e
  DOWNLOAD_DIR ${PROJECT_SOURCE_DIR}/.cache/downloads
  DOWNLOAD_NAME sdl-4efb4a0d95e8187a77f2574d197e6843e483c5bf.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP OFF
  EXCLUDE_FROM_ALL SYSTEM)
FetchContent_MakeAvailable(sdl)
