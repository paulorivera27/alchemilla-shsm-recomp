# alchemilla-module-tables: writes the tables of a game module; scripts/prepare-game.sh runs it in a package.
add_executable(alchemilla-module-tables EXCLUDE_FROM_ALL module_tables.cpp)
target_compile_features(alchemilla-module-tables PRIVATE cxx_std_20)
target_compile_options(alchemilla-module-tables PRIVATE -Wall -Wextra -Wshadow)
add_test(NAME alchemilla-module-tables-test
  COMMAND "${CMAKE_SOURCE_DIR}/tests/module_tables/module_tables_test.sh" $<TARGET_FILE:alchemilla-module-tables>)
set_tests_properties(alchemilla-module-tables-test PROPERTIES LABELS alchemilla)
add_dependencies(alchemilla-tests alchemilla-module-tables)
