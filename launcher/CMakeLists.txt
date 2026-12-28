# The launcher: thawmere-launcher-logic (settings, controls, backups, save states, reading the disc image and its font
# and sound, starting the game), thawmere-pages (the pages, also used by the menu in the game) and the program
# thawmere-launcher.
add_library(thawmere-launcher-logic STATIC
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
find_package(zlib-ng 2.1 CONFIG REQUIRED)
target_link_libraries(thawmere-launcher-logic PUBLIC ${AURORA_SDL3_TARGET} PRIVATE zlib-ng::zlib)

add_library(thawmere-pages STATIC controls_page.cpp frost.cpp graphics_start.cpp importer.cpp pages.cpp rml.cpp)
target_link_libraries(thawmere-pages PUBLIC thawmere-launcher-logic aurora::core PRIVATE dawn::webgpu_dawn)
target_include_directories(thawmere-pages PRIVATE
  "${CMAKE_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/GXRuntime/graphics/aurora/lib")

add_executable(thawmere-launcher main.cpp)
target_link_libraries(thawmere-launcher PRIVATE thawmere-pages aurora::core aurora::gx aurora::vi)
target_compile_definitions(thawmere-launcher PRIVATE
  THAWMERE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
  THAWMERE_BUILD_DIR="${CMAKE_BINARY_DIR}")

foreach(target thawmere-launcher-logic thawmere-pages thawmere-launcher)
  target_compile_features(${target} PUBLIC cxx_std_20)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wshadow)
  target_include_directories(${target} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/native")
endforeach()

foreach(name settings backups controls game disc_font disc_import disc_sound input_capture pad_keys paths request
    states)
  string(REPLACE "_" "-" suffix ${name})
  set(target thawmere-launcher-${suffix}-test)
  add_executable(${target} EXCLUDE_FROM_ALL "${CMAKE_SOURCE_DIR}/tests/launcher/${name}_test.cpp")
  target_link_libraries(${target} PRIVATE thawmere-launcher-logic)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wshadow)
  target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/tests/common")
  target_compile_definitions(${target} PRIVATE THAWMERE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  add_test(NAME ${target} COMMAND ${target})
  set_tests_properties(${target} PROPERTIES LABELS thawmere)
  add_dependencies(thawmere-tests ${target})
endforeach()
find_package(Freetype REQUIRED)
target_link_libraries(thawmere-launcher-disc-font-test PRIVATE Freetype::Freetype zlib-ng::zlib)
target_link_libraries(thawmere-launcher-disc-sound-test PRIVATE zlib-ng::zlib)
