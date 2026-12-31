cmake_minimum_required(VERSION 3.25)
project(Alchemilla LANGUAGES C CXX)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

enable_testing()
include(cmake/sdl3.cmake)
include(cmake/zlib-ng.cmake)
add_subdirectory(extern/DolRecomp EXCLUDE_FROM_ALL)
add_subdirectory(native)
add_subdirectory(launcher)
add_subdirectory(tools/module_tables ${CMAKE_BINARY_DIR}/tools)
