set(GXR "${CMAKE_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/GXRuntime")
set(STATICRECOMP_ABI_DIR "${CMAKE_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Source/Core/Core/PowerPC/StaticRecomp")

set_source_files_properties(rvlax.c PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

add_executable(thawmere-native
  ai.c
  audio.c
  audio_sink.c
  axprobe.c
  boot.c
  dvd.c
  events.c
  gx.c
  gx_sync.c
  gxfifo.c
  hooks.c
  interp.c
  ios_info.c
  locked_cache.c
  module_path.c
  nand.c
  os.c
  pace.c
  pad_script.c
  wpad.c
  kpadprobe.c
  kpad.c
  kpad_hooks.c
  kpad_tuning.c
  runner.c
  rvlax.c
  rvlax_dsp.c
  rvlax_hooks.c
  rvlax_layout.c
  sym_map.c
  system.c
  threads.c
  timers.c
  vi.c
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

set(THAWMERE_RUNNER_CORE
  ai.c
  audio.c
  audio_sink.c
  boot.c
  dvd.c
  events.c
  gx.c
  hooks.c
  ios_info.c
  sym_map.c
  timers.c
  "${GXR}/src/core/cpu.c"
  "${GXR}/src/core/cpu_exception.c"
  "${GXR}/src/core/cpu_interpreter.c"
  "${GXR}/src/core/cpu_interpreter_table.c"
  "${GXR}/src/core/cpu_interpreter_float.c"
  "${GXR}/src/core/cpu_interpreter_integer.c")

add_executable(thawmere-dvd-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/dvd/read_test.c"
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-dvd-test PRIVATE c_std_11)
target_include_directories(thawmere-dvd-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-dvd-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-nand-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/nand/nand_test.c"
  nand.c
  system.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-nand-test PRIVATE c_std_11)
target_include_directories(thawmere-nand-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-nand-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-pad-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/pad/pad_test.c"
  pad_script.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-pad-test PRIVATE c_std_11)
target_include_directories(thawmere-pad-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-pad-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-wpad-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/wpad/wpad_test.c"
  wpad.c
  pad_script.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-wpad-test PRIVATE c_std_11)
target_include_directories(thawmere-wpad-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-wpad-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-kpad-tuning-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/kpad_tuning/kpad_tuning_test.c"
  kpad_tuning.c
  sym_map.c)
target_compile_features(thawmere-kpad-tuning-test PRIVATE c_std_11)
target_include_directories(thawmere-kpad-tuning-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-kpad-tuning-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-kpad-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/kpad/kpad_test.c"
  kpad.c
  kpad_hooks.c
  kpad_tuning.c
  wpad.c
  pad_script.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-kpad-test PRIVATE c_std_11)
target_include_directories(thawmere-kpad-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-kpad-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-timers-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/timers/tick_test.c"
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-timers-test PRIVATE c_std_11)
target_include_directories(thawmere-timers-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-timers-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-vi-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/vi/vi_test.c"
  vi.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-vi-test PRIVATE c_std_11)
target_include_directories(thawmere-vi-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-vi-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-ai-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/ai/ai_test.c"
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-ai-test PRIVATE c_std_11)
target_include_directories(thawmere-ai-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-ai-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-gx-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/gx/gx_test.c"
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-gx-test PRIVATE c_std_11)
target_include_directories(thawmere-gx-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-gx-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-gx-sync-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/gx/sync_test.c"
  gx_sync.c
  gxfifo.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-gx-sync-test PRIVATE c_std_11)
target_include_directories(thawmere-gx-sync-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-gx-sync-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-locked-cache-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/locked_cache/locked_cache_test.c"
  locked_cache.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-locked-cache-test PRIVATE c_std_11)
target_include_directories(thawmere-locked-cache-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-locked-cache-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-report-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/system/report_test.c"
  system.c
  nand.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-report-test PRIVATE c_std_11)
target_include_directories(thawmere-report-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-report-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-gx-shadow-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/gx_shadow/shadow_test.cpp"
  gx_shadow.cpp)
target_compile_features(thawmere-gx-shadow-test PRIVATE cxx_std_17)
target_include_directories(thawmere-gx-shadow-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(thawmere-gx-layout-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/gx_hooks/layout_test.cpp"
  gx_layout.cpp)
target_compile_features(thawmere-gx-layout-test PRIVATE cxx_std_17)
target_include_directories(thawmere-gx-layout-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(thawmere-gxfifo-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/gxfifo/gxfifo_test.c"
  gxfifo.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-gxfifo-test PRIVATE c_std_11)
target_include_directories(thawmere-gxfifo-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-gxfifo-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-rvlax-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/rvlax/core_test.c"
  rvlax.c
  rvlax_dsp.c
  rvlax_layout.c)
target_compile_features(thawmere-rvlax-test PRIVATE c_std_11)
target_compile_options(thawmere-rvlax-test PRIVATE
  -fsanitize=float-cast-overflow
  -fno-sanitize-recover=float-cast-overflow)
target_link_options(thawmere-rvlax-test PRIVATE -fsanitize=float-cast-overflow)
target_include_directories(thawmere-rvlax-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-rvlax-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-rvlax-voice-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/rvlax/voice_test.c"
  rvlax.c
  rvlax_dsp.c
  rvlax_layout.c)
target_compile_features(thawmere-rvlax-voice-test PRIVATE c_std_11)
target_include_directories(thawmere-rvlax-voice-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-rvlax-voice-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-rvlax-glue-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/rvlax/glue_test.c"
  rvlax.c
  rvlax_dsp.c
  rvlax_hooks.c
  rvlax_layout.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-rvlax-glue-test PRIVATE c_std_11)
target_include_directories(thawmere-rvlax-glue-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-rvlax-glue-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-sink-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/audio/sink_test.c"
  audio_sink.c)
target_compile_features(thawmere-sink-test PRIVATE c_std_11)
target_include_directories(thawmere-sink-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(thawmere-fanout-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/audio/fanout_test.c"
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-fanout-test PRIVATE c_std_11)
target_include_directories(thawmere-fanout-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-fanout-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-module-path-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/module_path/module_path_test.c"
  module_path.c)
target_compile_features(thawmere-module-path-test PRIVATE c_std_11)
target_include_directories(thawmere-module-path-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(thawmere-pace-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/pace/pace_test.c"
  pace.c)
target_compile_features(thawmere-pace-test PRIVATE c_std_11)
target_include_directories(thawmere-pace-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

find_package(PkgConfig REQUIRED)
if(NOT TARGET xxhash)
  pkg_check_modules(THAWMERE_XXHASH REQUIRED IMPORTED_TARGET libxxhash)
  add_library(xxhash INTERFACE)
  target_link_libraries(xxhash INTERFACE PkgConfig::THAWMERE_XXHASH)
endif()
find_package(GTest CONFIG REQUIRED)
if(NOT TARGET gtest)
  add_library(gtest INTERFACE)
  target_link_libraries(gtest INTERFACE GTest::gtest)
  add_library(gtest_main INTERFACE)
  target_link_libraries(gtest_main INTERFACE GTest::gtest_main)
endif()
find_package(absl CONFIG REQUIRED GLOBAL)
find_package(ZLIB REQUIRED GLOBAL)
find_package(PNG REQUIRED GLOBAL)
find_package(Freetype REQUIRED GLOBAL)
find_package(SQLite3 REQUIRED GLOBAL)
find_package(zstd CONFIG REQUIRED GLOBAL)
set(AURORA_DAWN_PROVIDER package CACHE STRING "" FORCE)
set(AURORA_SDL3_PROVIDER system CACHE STRING "" FORCE)
set(AURORA_SDL3_LINKAGE shared CACHE STRING "" FORCE)
set(AURORA_ENABLE_CARD OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_DVD OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_RMLUI OFF CACHE BOOL "" FORCE)
add_subdirectory("${GXR}/graphics/aurora" aurora EXCLUDE_FROM_ALL)
target_sources(thawmere-native PRIVATE gx_aurora.cpp gx_hooks.cpp gx_layout.cpp gx_shadow.cpp realtime.c)
target_compile_features(thawmere-native PRIVATE cxx_std_20)
target_include_directories(thawmere-native PRIVATE "${GXR}/graphics/aurora/lib")
target_link_libraries(thawmere-native PRIVATE aurora::core aurora::gx aurora::vi PNG::PNG xxhash ${AURORA_SDL3_TARGET})
