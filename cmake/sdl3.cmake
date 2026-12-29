# Selects the SDL3 that Aurora links: the system's shared SDL3, or a pinned release built from source where the system
# has none or an older one.
find_package(SDL3 3.4 CONFIG QUIET GLOBAL)
if(SDL3_FOUND)
  set(AURORA_SDL3_PROVIDER system CACHE STRING "" FORCE)
  set(AURORA_SDL3_LINKAGE shared CACHE STRING "" FORCE)
else()
  message(STATUS "SDL3: 3.4 or newer is not installed, downloading a pinned release")
  set(AURORA_SDL3_PROVIDER vendor CACHE STRING "" FORCE)
  set(AURORA_SDL3_LINKAGE static CACHE STRING "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  include(FetchContent)
  FetchContent_Declare(SDL
    URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.10/SDL3-3.4.10.tar.gz
    URL_HASH SHA256=12b34280415ec8418c864408b93d008a20a6530687ee613d60bfbd20411f2785
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(SDL)
endif()
