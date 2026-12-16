# Top-level build for the C++ rewrite of the Intsect Hive engine.
#
# Phase 0 goal: a clean, self-contained C++23 project that configures, builds,
# and runs an (empty) test suite, with sanitizers in debug and a guardrail that
# rejects banned language constructs. See intsect-docs/CPP_DIALECT.md.

cmake_minimum_required(VERSION 3.24)

project(Intsect
  VERSION 0.0.0
  DESCRIPTION "C++ rewrite of the Intsect Hive engine"
  LANGUAGES CXX)

# Keep the language strict: C++23, no compiler extensions, standard required.
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Default to Debug when no build type is given (single-config generators).
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# Fast iteration toggles: allow a configure/build path that skips tests and
# test framework fetch while still building CLI and tools.
option(INTSECT_BUILD_TOOLS "Build intsect developer tools target" ON)
option(INTSECT_BUILD_TESTS "Build intsect test targets" ON)
option(INTSECT_VALIDATE_BESTMOVE "Validate the best-move result in the CLI" ON)

add_compile_definitions(
  $<$<CONFIG:Release>:SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_OFF>
  $<$<CONFIG:MinSizeRel>:SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_OFF>
  $<$<CONFIG:Debug>:SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_TRACE>
  $<$<CONFIG:RelWithDebInfo>:SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_TRACE>)

# Shared compiler options: warnings-as-errors, C++23, and debug sanitizers.
# Everything links this INTERFACE target so the rules apply uniformly.
include(CompilerOptions)

enable_testing()

# Lightweight test framework, fetched at configure time (network needed once).
# doctest 2.4.11 ships an old cmake_minimum_required that CMake 4 rejects; this
# variable tells CMake to treat that subproject as if it targeted policy 3.5.
if(INTSECT_BUILD_TESTS)
  include(FetchContent)
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
  FetchContent_Declare(doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG v2.4.11)
  FetchContent_MakeAvailable(doctest)
endif()

# spdlog is built as a compiled static library. Its examples, tests, and
# install rules are not needed by Intsect.
include(FetchContent)
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(SPDLOG_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(spdlog
  GIT_REPOSITORY https://github.com/gabime/spdlog.git
  GIT_TAG v1.15.3)
FetchContent_MakeAvailable(spdlog)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(spdlog PRIVATE
    $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
    $<$<CONFIG:Debug>:-fsanitize=address>
    $<$<CONFIG:Debug>:-fsanitize=undefined>
    $<$<CONFIG:Debug>:-fsanitize-trap=undefined>)
elseif(MSVC)
  target_compile_options(spdlog PRIVATE
    $<$<CONFIG:Debug>:/fsanitize=address>)
endif()

add_subdirectory(intsect-engine)
add_subdirectory(intsect-cli)
add_subdirectory(intsect-arenant)

if(INTSECT_BUILD_TOOLS)
  add_subdirectory(intsect-tools)
endif()

if(INTSECT_BUILD_TESTS)
  add_subdirectory(intsect-tests)
endif()
