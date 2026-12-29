# Provides zlib-ng::zlib: the system's zlib-ng, or a pinned release built from source where the system has none.
find_package(zlib-ng 2.1 CONFIG QUIET GLOBAL)
if(NOT TARGET zlib-ng::zlib)
  message(STATUS "zlib-ng: not installed, downloading a pinned release")
  include(FetchContent)
  block()
    set(BUILD_TESTING OFF)
    FetchContent_Declare(zlib-ng
      URL https://github.com/zlib-ng/zlib-ng/archive/refs/tags/2.3.3.tar.gz
      URL_HASH SHA256=f9c65aa9c852eb8255b636fd9f07ce1c406f061ec19a2e7d508b318ca0c907d1
      DOWNLOAD_EXTRACT_TIMESTAMP FALSE
      EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(zlib-ng)
  endblock()
endif()
