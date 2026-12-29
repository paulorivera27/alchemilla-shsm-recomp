set(GXR "${CMAKE_SOURCE_DIR}/extern/RecompCore/GXRuntime")
set(AURORA "${CMAKE_SOURCE_DIR}/extern/aurora")
set(STATICRECOMP_ABI_DIR "${CMAKE_SOURCE_DIR}/extern/RecompCore/Source/Core/Core/PowerPC/StaticRecomp")

set_source_files_properties(rvlax.c PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

file(GLOB THAWMERE_OWN_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
  "${CMAKE_SOURCE_DIR}/tests/*/*.c"
  "${CMAKE_SOURCE_DIR}/tests/*/*.cpp")
set_property(SOURCE ${THAWMERE_OWN_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -Wall -Wextra -Wshadow)

add_executable(thawmere-native
  ai.c
  audio.c
  audio_sink.c
  boot.c
  camera.c
  dvd.c
  events.c
  gx.c
  gx_sync.c
  gxfifo.c
  hooks.c
  host_file.c
  inflate_hooks.c
  interp.c
  ios_info.c
  locked_cache.c
  mesh.c
  mesh_layout.c
  module_path.c
  nand.c
  os.c
  pace.c
  pad_script.c
  host_input.c
  speaker.c
  state.c
  state_file.c
  state_io.c
  stm.c
  wpad.c
  kpad.c
  kpad_hooks.c
  kpad_tuning.c
  runner.c
  rvlax.c
  rvlax_dsp.c
  rvlax_hooks.c
  rvlax_layout.c
  sc.c
  skip_intro.c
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
  host_file.c
  ios_info.c
  state_io.c
  sym_map.c
  timers.c
  "${GXR}/src/core/cpu.c"
  "${GXR}/src/core/cpu_exception.c"
  "${GXR}/src/core/cpu_interpreter.c"
  "${GXR}/src/core/cpu_interpreter_table.c"
  "${GXR}/src/core/cpu_interpreter_float.c"
  "${GXR}/src/core/cpu_interpreter_integer.c")

add_custom_target(thawmere-tests)

# thawmere_add_test(<name> [CORE] <source>...): a test program thawmere-<name>-test, built on request. Sources ending
# in _test.c or _test.cpp are relative to tests/, the others to native/; CORE adds THAWMERE_RUNNER_CORE.
function(thawmere_add_test name)
  cmake_parse_arguments(PARSE_ARGV 1 ARG "CORE" "" "")
  set(target thawmere-${name}-test)
  set(sources "")
  foreach(source IN LISTS ARG_UNPARSED_ARGUMENTS)
    if(source MATCHES "_test\\.(c|cpp)$")
      list(APPEND sources "${CMAKE_SOURCE_DIR}/tests/${source}")
    else()
      list(APPEND sources "${source}")
    endif()
  endforeach()
  if(ARG_CORE)
    list(APPEND sources ${THAWMERE_RUNNER_CORE})
  endif()
  add_executable(${target} EXCLUDE_FROM_ALL ${sources})
  target_compile_features(${target} PRIVATE c_std_11 cxx_std_17)
  target_include_directories(${target} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}/tests/common"
    "${GXR}/include"
    "${STATICRECOMP_ABI_DIR}")
  if(THAWMERE_LIBM)
    target_link_libraries(${target} PRIVATE ${THAWMERE_LIBM})
  endif()
  add_test(NAME ${target} COMMAND ${target})
  set_tests_properties(${target} PROPERTIES LABELS thawmere)
  add_dependencies(thawmere-tests ${target})
endfunction()

thawmere_add_test(dvd CORE dvd/read_test.c)
thawmere_add_test(dvd-hooks CORE dvd/hooks_test.c)
thawmere_add_test(boot CORE boot/boot_test.c)
thawmere_add_test(host-file host_file/host_file_test.c host_file.c)
thawmere_add_test(nand CORE nand/nand_test.c nand.c sc.c)
thawmere_add_test(sc CORE sc/sc_test.c sc.c nand.c)
thawmere_add_test(pad CORE pad/pad_test.c pad_script.c)
thawmere_add_test(wpad CORE wpad/wpad_test.c wpad.c pad_script.c host_input.c speaker.c)
thawmere_add_test(kpad-tuning kpad_tuning/kpad_tuning_test.c kpad_tuning.c sym_map.c)
thawmere_add_test(kpad CORE kpad/kpad_test.c kpad.c kpad_hooks.c kpad_tuning.c wpad.c pad_script.c host_input.c
  speaker.c)
thawmere_add_test(host-input host_input/host_input_test.c host_input.c pad_script.c)
target_link_options(thawmere-host-input-test PRIVATE -Wl,--wrap=malloc -Wl,--wrap=calloc)
thawmere_add_test(speaker speaker/speaker_test.c speaker.c)
thawmere_add_test(timers CORE timers/tick_test.c)
thawmere_add_test(timers-native CORE timers/native_test.c)
thawmere_add_test(vi CORE vi/vi_test.c vi.c sc.c nand.c)
thawmere_add_test(ai CORE ai/ai_test.c)
thawmere_add_test(gx CORE gx/gx_test.c)
thawmere_add_test(gx-sync CORE gx/sync_test.c gx_sync.c gxfifo.c)
thawmere_add_test(locked-cache CORE locked_cache/locked_cache_test.c locked_cache.c)
thawmere_add_test(mesh CORE mesh/mesh_test.c mesh.c mesh_layout.c)
thawmere_add_test(skip-intro skip_intro/skip_intro_test.c skip_intro.c)
thawmere_add_test(stm CORE stm/stm_test.c stm.c)
thawmere_add_test(report CORE system/report_test.c system.c)
thawmere_add_test(gx-shadow gx_shadow/shadow_test.cpp gx_shadow.cpp)
thawmere_add_test(gx-layout gx_hooks/layout_test.cpp gx_layout.cpp)
thawmere_add_test(gx-indices gx/primitive_indices_test.cpp)
target_include_directories(thawmere-gx-indices-test PRIVATE "${AURORA}/include" "${AURORA}/lib")
thawmere_add_test(gxfifo CORE gxfifo/gxfifo_test.c gxfifo.c)
thawmere_add_test(rvlax rvlax/core_test.c rvlax.c state_io.c rvlax_dsp.c rvlax_layout.c)
target_compile_options(thawmere-rvlax-test PRIVATE
  -fsanitize=float-cast-overflow
  -fno-sanitize-recover=float-cast-overflow)
target_link_options(thawmere-rvlax-test PRIVATE -fsanitize=float-cast-overflow)
thawmere_add_test(rvlax-voice rvlax/voice_test.c rvlax.c state_io.c rvlax_dsp.c rvlax_layout.c)
thawmere_add_test(rvlax-glue CORE rvlax/glue_test.c rvlax.c rvlax_dsp.c rvlax_hooks.c rvlax_layout.c)
thawmere_add_test(sink audio/sink_test.c audio_sink.c)
thawmere_add_test(fanout CORE audio/fanout_test.c)
thawmere_add_test(module-path module_path/module_path_test.c module_path.c)
thawmere_add_test(pace pace/pace_test.c pace.c)
thawmere_add_test(picture picture/picture_test.c picture.c)
thawmere_add_test(player-options player_options/player_options_test.c player_options.c)
thawmere_add_test(sym-map sym_map/sym_map_test.c sym_map.c)
thawmere_add_test(hooks CORE hooks/hooks_test.c)
thawmere_add_test(interp CORE interp/interp_test.c interp.c locked_cache.c)
thawmere_add_test(fpu-madd CORE fpu/madd_test.c)
target_include_directories(thawmere-fpu-madd-test PRIVATE "${GXR}/src")
target_compile_options(thawmere-fpu-madd-test PRIVATE -ffp-contract=off -fno-fast-math)

find_package(PkgConfig REQUIRED)
if(NOT TARGET xxHash::xxhash)
  pkg_check_modules(THAWMERE_XXHASH REQUIRED IMPORTED_TARGET libxxhash)
  add_library(xxhash INTERFACE)
  target_link_libraries(xxhash INTERFACE PkgConfig::THAWMERE_XXHASH)
  add_library(xxHash::xxhash ALIAS xxhash)
endif()
find_package(GTest CONFIG REQUIRED)
if(NOT TARGET gtest)
  add_library(gtest INTERFACE)
  target_link_libraries(gtest INTERFACE GTest::gtest)
  add_library(gtest_main INTERFACE)
  target_link_libraries(gtest_main INTERFACE GTest::gtest_main)
endif()
if(NOT TARGET nlohmann_json::nlohmann_json)
  add_library(nlohmann_json INTERFACE)
  add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_json)
endif()
find_package(absl CONFIG REQUIRED GLOBAL)
find_package(ZLIB REQUIRED GLOBAL)
find_package(PNG REQUIRED GLOBAL)
find_package(Freetype REQUIRED GLOBAL)
find_package(SQLite3 REQUIRED GLOBAL)
find_package(zstd CONFIG REQUIRED GLOBAL)
set(AURORA_DAWN_PROVIDER package CACHE STRING "" FORCE)
set(AURORA_ENABLE_CARD OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_DVD OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_THP OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_RMLUI ON CACHE BOOL "" FORCE)
add_subdirectory("${AURORA}" aurora EXCLUDE_FROM_ALL SYSTEM)
thawmere_add_test(menu-keys menu_keys/menu_keys_test.cpp menu_keys.cpp)
target_include_directories(thawmere-menu-keys-test PRIVATE
  "$<TARGET_PROPERTY:${AURORA_SDL3_TARGET},INTERFACE_INCLUDE_DIRECTORIES>")
# The SDL input layer is tested against fake SDL entry points: the headers only, no SDL library.
thawmere_add_test(host-sdl host_sdl/host_sdl_test.c host_sdl.c host_input.c pad_script.c)
target_include_directories(thawmere-host-sdl-test PRIVATE
  "$<TARGET_PROPERTY:${AURORA_SDL3_TARGET},INTERFACE_INCLUDE_DIRECTORIES>")
target_sources(thawmere-native PRIVATE game_menu.cpp menu_keys.cpp gx_aurora.cpp gx_copies.cpp gx_hooks.cpp gx_layout.cpp gx_shadow.cpp picture.c player_options.c realtime.c host_sdl.c texture_pack.cpp)
target_compile_features(thawmere-native PRIVATE cxx_std_20)
target_include_directories(thawmere-native PRIVATE "${AURORA}/lib")
target_link_libraries(thawmere-native PRIVATE thawmere-pages aurora::core aurora::gx aurora::vi PNG::PNG zlib-ng::zlib xxHash::xxhash ${AURORA_SDL3_TARGET})
thawmere_add_test(gx-copies gx_copies/copies_test.cpp gx_copies.cpp)
target_include_directories(thawmere-gx-copies-test PRIVATE "${AURORA}/include")
target_link_libraries(thawmere-gx-copies-test PRIVATE xxHash::xxhash)
thawmere_add_test(gx-palette CORE gx_hooks/palette_test.cpp gx_hooks.cpp gx_copies.cpp gx_layout.cpp gx_shadow.cpp
  gx_sync.c gxfifo.c)
target_compile_features(thawmere-gx-palette-test PRIVATE cxx_std_20)
target_include_directories(thawmere-gx-palette-test PRIVATE "${AURORA}/lib")
target_link_libraries(thawmere-gx-palette-test PRIVATE aurora::core aurora::gx aurora::vi xxHash::xxhash)
thawmere_add_test(inflate CORE inflate/inflate_test.c inflate_hooks.c)
target_link_libraries(thawmere-inflate-test PRIVATE zlib-ng::zlib)
thawmere_add_test(state CORE state/state_test.c state_file.c)
target_link_libraries(thawmere-state-test PRIVATE zlib-ng::zlib)
thawmere_add_test(state-requests state/requests_test.c state.c state_file.c state_io.c)
target_link_libraries(thawmere-state-requests-test PRIVATE zlib-ng::zlib)
