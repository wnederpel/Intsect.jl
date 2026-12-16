# The arenant: arena runner that pits UHP engine binaries against each other.
# C++ port of src/arenant/arenant.jl (binary engines only; see arenant.hpp).

find_package(Threads REQUIRED)

add_library(intsect-arenant-lib STATIC
  src/arenant.cpp
  src/process.cpp)

target_include_directories(intsect-arenant-lib
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_link_libraries(intsect-arenant-lib
  PUBLIC
    intsect-engine
    Threads::Threads
  PRIVATE
    intsect_options)

add_executable(intsect-arenant
  src/main.cpp)

target_link_libraries(intsect-arenant PRIVATE
  intsect-arenant-lib
  intsect_options)

intsect_copy_runtime_deps(intsect-arenant)
