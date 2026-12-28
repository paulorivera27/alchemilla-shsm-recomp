cmake_minimum_required(VERSION 3.25)
project(Thawmere LANGUAGES C CXX)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

enable_testing()
add_subdirectory(extern/DolRecomp EXCLUDE_FROM_ALL)
add_subdirectory(native)
add_subdirectory(launcher)
