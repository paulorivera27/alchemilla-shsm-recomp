set(GXR "${CMAKE_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/GXRuntime")
set(STATICRECOMP_ABI_DIR "${CMAKE_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Source/Core/Core/PowerPC/StaticRecomp")

set_source_files_properties(rvlax.c PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

add_executable(thawmere-native
  audio.c
  audio_sink.c
  axprobe.c
  axtrace.c
  bluetooth.c
  boot.c
  dvd.c
  events.c
  gx.c
  hooks.c
  interp.c
  ios_info.c
  locked_cache.c
  os.c
  runner.c
  rvlax.c
  rvlax_dsp.c
  rvlax_hooks.c
  rvlax_layout.c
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

set(THAWMERE_RUNNER_CORE
  audio.c
  audio_sink.c
  bluetooth.c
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

add_executable(thawmere-audio-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/audio/stand_in_test.c"
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-audio-test PRIVATE c_std_11)
target_include_directories(thawmere-audio-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-audio-test PRIVATE ${THAWMERE_LIBM})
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
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-report-test PRIVATE c_std_11)
target_include_directories(thawmere-report-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-report-test PRIVATE ${THAWMERE_LIBM})
endif()

add_executable(thawmere-axtrace-test EXCLUDE_FROM_ALL
  "${CMAKE_SOURCE_DIR}/tests/axtrace/axtrace_test.c"
  axtrace.c
  ${THAWMERE_RUNNER_CORE})
target_compile_features(thawmere-axtrace-test PRIVATE c_std_11)
target_include_directories(thawmere-axtrace-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${GXR}/include"
  "${STATICRECOMP_ABI_DIR}")
if(THAWMERE_LIBM)
  target_link_libraries(thawmere-axtrace-test PRIVATE ${THAWMERE_LIBM})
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
