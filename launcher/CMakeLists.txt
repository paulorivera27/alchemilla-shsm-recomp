# The launcher: alchemilla-launcher-logic (settings, controls, backups, save states, reading the disc image and its font
# and sound, starting the game), alchemilla-pages (the pages, also used by the menu in the game) and the program
# alchemilla-launcher.
add_library(alchemilla-launcher-logic STATIC
  backups.cpp
  clock.cpp
  controls.cpp
  disc_data.cpp
  disc_font.cpp
  disc_import.cpp
  disc_sound.cpp
  game.cpp
  input_capture.cpp
  outline_font.cpp
  pad_keys.cpp
  paths.cpp
  request.cpp
  settings.cpp
  states.cpp
  "${CMAKE_SOURCE_DIR}/native/host_input.c"
  "${CMAKE_SOURCE_DIR}/native/module_path.c"
  "${CMAKE_SOURCE_DIR}/native/pad_script.c")
target_link_libraries(alchemilla-launcher-logic PUBLIC ${AURORA_SDL3_TARGET} PRIVATE zlib-ng::zlib)

add_library(alchemilla-pages STATIC controls_page.cpp frost.cpp graphics_start.cpp importer.cpp pages.cpp rml.cpp)
target_link_libraries(alchemilla-pages PUBLIC alchemilla-launcher-logic aurora::core PRIVATE dawn::webgpu_dawn)
target_include_directories(alchemilla-pages PRIVATE "${CMAKE_SOURCE_DIR}/extern/aurora/lib")
target_compile_definitions(alchemilla-pages PRIVATE ALCHEMILLA_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

add_executable(alchemilla-launcher main.cpp)
target_link_libraries(alchemilla-launcher PRIVATE alchemilla-pages aurora::core aurora::gx aurora::vi)
target_compile_definitions(alchemilla-launcher PRIVATE
  ALCHEMILLA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
  ALCHEMILLA_BUILD_DIR="${CMAKE_BINARY_DIR}")

foreach(target alchemilla-launcher-logic alchemilla-pages alchemilla-launcher)
  target_compile_features(${target} PUBLIC cxx_std_20)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wshadow)
  target_include_directories(${target} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/native")
endforeach()

foreach(name settings backups controls game disc_font disc_import disc_sound input_capture pad_keys paths request
    states)
  string(REPLACE "_" "-" suffix ${name})
  set(target alchemilla-launcher-${suffix}-test)
  add_executable(${target} EXCLUDE_FROM_ALL "${CMAKE_SOURCE_DIR}/tests/launcher/${name}_test.cpp")
  target_link_libraries(${target} PRIVATE alchemilla-launcher-logic)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wshadow)
  target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/tests/common")
  target_compile_definitions(${target} PRIVATE ALCHEMILLA_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  add_test(NAME ${target} COMMAND ${target})
  set_tests_properties(${target} PROPERTIES LABELS alchemilla)
  add_dependencies(alchemilla-tests ${target})
endforeach()
find_package(Freetype REQUIRED)
target_link_libraries(alchemilla-launcher-disc-font-test PRIVATE Freetype::Freetype zlib-ng::zlib)
target_link_libraries(alchemilla-launcher-disc-sound-test PRIVATE zlib-ng::zlib)
