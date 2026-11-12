set(GXR "${CMAKE_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/GXRuntime")
set(STATICRECOMP_ABI_DIR "${CMAKE_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Source/Core/Core/PowerPC/StaticRecomp")

add_executable(thawmere-native
  bluetooth.c
  boot.c
  dvd.c
  events.c
  hooks.c
  interp.c
  ios_info.c
  os.c
  runner.c
  sym_map.c
  system.c
  threads.c
  timers.c
  "${GXR}/src/core/cpu.c"
  "${GXR}/src/core/cpu_exception.c"
  "${GXR}/src/core/cpu_interpreter.c"
  "${GXR}/src/core/cpu_interpreter_table.c"
  "${GXR}/src/core/cpu_interpreter_float.c"
  "${GXR}/src/core/cpu_interpreter_integer.c"
  "${GXR}/src/loader.c")

target_compile_features(thawmere-native PRIVATE c_std_11)
target_compile_definitions(thawmere-native PRIVATE
  THAWMERE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
  THAWMERE_BUILD_DIR="${CMAKE_BINARY_DIR}")
target_include_directories(thawmere-native PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
target_link_libraries(thawmere-native PRIVATE ${CMAKE_DL_LIBS})

find_library(THAWMERE_LIBM m)
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-native PRIVATE ${THAWMERE_LIBM})
endif()
