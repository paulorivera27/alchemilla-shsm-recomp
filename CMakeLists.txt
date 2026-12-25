cmake_minimum_required(VERSION 3.25)
project(Thawmere LANGUAGES C CXX)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(MODERNGEKKO_REQUIRED_DISC_ID "${GAME_DISC_ID}" CACHE STRING "" FORCE)
set(MODERNGEKKO_ENABLE_DOLPHIN_RUNTIME OFF CACHE BOOL "" FORCE)
set(MODERNGEKKO_ENABLE_DISC_TOOL OFF CACHE BOOL "" FORCE)

enable_testing()
add_subdirectory(lib/ModernGekko)
add_subdirectory(native)
add_subdirectory(launcher)
