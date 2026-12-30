add_executable(intsect-tests
  unit/smoke_test.cpp
  unit/types_test.cpp
  unit/tile_test.cpp
  unit/action_test.cpp
  unit/transposition_table_test.cpp
  unit/hex_set_test.cpp
  unit/board_state_test.cpp
  unit/move_generation_test.cpp
  unit/game_string_roundtrip_test.cpp
  unit/deep_stack_test.cpp
  unit/selfplay_invariants_test.cpp
  unit/evaluate_test.cpp
  unit/perft_diff_test.cpp
  unit/arenant_test.cpp)

target_link_libraries(intsect-tests PRIVATE
  intsect-tooling
  intsect-engine
  intsect-arenant-lib
  intsect_options)

# Include doctest as a SYSTEM header so our warnings-as-errors do not fire on
# doctest's own code (e.g. its use of __COUNTER__ under -Wpedantic).
target_include_directories(intsect-tests SYSTEM PRIVATE ${doctest_SOURCE_DIR})

# doctest.h includes <ciso646> on Clang, and GCC's libstdc++ <ciso646> emits a
# #warning ("not a standard header since C++20"). #warning is not suppressed in
# system headers, so under -Werror it fails the build on the ubuntu runners.
# doctest is third-party test-only code, so silence just that diagnostic here.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(intsect-tests PRIVATE "-Wno-#warnings")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_compile_options(intsect-tests PRIVATE -Wno-cpp)
endif()

intsect_copy_runtime_deps(intsect-tests)

# Register each doctest TEST_CASE with CTest so `ctest` runs them individually.
include(${doctest_SOURCE_DIR}/scripts/cmake/doctest.cmake)
doctest_discover_tests(intsect-tests ADD_LABELS TRUE)
