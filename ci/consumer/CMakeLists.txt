# A tiny "downstream" project used by CI (see ci/run.rb) to check
# that gperftools can be consumed in the usual CMake ways:
#
#   installed, via find_package:
#     cmake -S ci/consumer -B b -DCMAKE_PREFIX_PATH=<gperftools prefix>
#   as a subproject, via add_subdirectory (FetchContent is the same):
#     cmake -S ci/consumer -B b -DGPERFTOOLS_SOURCE_DIR=<gperftools src>
cmake_minimum_required(VERSION 3.15)
project(gperftools_consumer LANGUAGES C CXX)

# Windows: put our exe next to gperftools DLLs from add_subdirectory.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

add_executable(consumer consumer.cc)

if(GPERFTOOLS_SOURCE_DIR)
  # Exercise add_subdirectory isolation: parent has CTest enabled,
  # conflicting targets, a config.h in its include path, and poisoned
  # probe state. None of these should collide with or leak into/out of
  # gperftools.
  include(CTest)

  file(WRITE "${CMAKE_BINARY_DIR}/config.h"
    "#error \"gperftools picked up parent config.h!\"\n")
  include_directories("${CMAKE_BINARY_DIR}")

  set(CMAKE_REQUIRED_FLAGS "-gperftools-parent-probe-flag-must-not-leak")
  set(HAVE_UNISTD_H 0 CACHE INTERNAL "parent fake")
  set(HAVE_UNWIND_BACKTRACE 0 CACHE INTERNAL "parent fake")
  set(HAVE_MMAP 0)
  set(ENABLE_SIZED_DELETE 0)

  foreach(t IN ITEMS
    common low_level_alloc stacktrace aw_backtrace libbacktrace symbolize
    gtest run_benchmark tcmalloc profiler)
    add_library(${t} INTERFACE)
  endforeach()

  if(DEFINED CACHE{BUILD_SHARED_LIBS})
    set(_had_build_shared_libs ON)
  else()
    set(_had_build_shared_libs OFF)
  endif()

  add_subdirectory(${GPERFTOOLS_SOURCE_DIR} gperftools)

  if(NOT _had_build_shared_libs AND DEFINED CACHE{BUILD_SHARED_LIBS})
    message(FATAL_ERROR "gperftools leaked BUILD_SHARED_LIBS into cache")
  endif()
  if(NOT CMAKE_REQUIRED_FLAGS STREQUAL "-gperftools-parent-probe-flag-must-not-leak")
    message(FATAL_ERROR "gperftools clobbered parent CMAKE_REQUIRED_FLAGS")
  endif()
  get_directory_property(_sub_tests DIRECTORY ${GPERFTOOLS_SOURCE_DIR} TESTS)
  if(_sub_tests)
    message(FATAL_ERROR "gperftools registered tests as a subproject: ${_sub_tests}")
  endif()
else()
  find_package(gperftools REQUIRED COMPONENTS tcmalloc)
endif()

target_link_libraries(consumer PRIVATE gperftools::tcmalloc)
if(TARGET gperftools::profiler)
  target_link_libraries(consumer PRIVATE gperftools::profiler)
  target_compile_definitions(consumer PRIVATE HAVE_PROFILER)
endif()
