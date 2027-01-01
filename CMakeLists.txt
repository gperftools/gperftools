cmake_minimum_required(VERSION 3.15...3.31)

project(gperftools VERSION 2.19.3 LANGUAGES C CXX
        DESCRIPTION "Performance tools for C++"
        HOMEPAGE_URL https://github.com/gperftools/gperftools)

# Are we the main project, or are we included via add_subdirectory
# or FetchContent? (PROJECT_IS_TOP_LEVEL needs cmake 3.21)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  set(GPERFTOOLS_IS_TOP_LEVEL ON)
else()
  set(GPERFTOOLS_IS_TOP_LEVEL OFF)
endif()

# Default to RelWithDebInfo, but only when we're the main project and
# the generator is single-config. Never override a user's choice.
get_property(GPERFTOOLS_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(GPERFTOOLS_IS_TOP_LEVEL AND NOT GPERFTOOLS_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Choose the build type" FORCE)
endif()

include(CheckCCompilerFlag)
include(CheckCXXCompilerFlag)
include(CheckCSourceCompiles)
include(CheckCXXSourceCompiles)
include(CheckFunctionExists)
include(CheckSymbolExists)
include(CMakeDependentOption)
include(CMakePushCheckState)
include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)

# Unlike autotools, we build just one malloc library: tcmalloc (with
# all the API extensions: MallocExtension and friends). How it
# behaves is selected by options below (at compile time) and by
# environment variables (at run time):
#
# * GPERFTOOLS_BUILD_MINIMAL builds tcmalloc without heap sampling,
#   heap profiler, emergency malloc and stack trace capturing (this is
#   what used to be tcmalloc_minimal). Windows builds default to it.
#
# * GPERFTOOLS_BUILD_DEBUGALLOC links debug allocator into
#   tcmalloc (except on windows, where it isn't supported). It is
#   only activated when TCMALLOC_DEBUGALLOC environment variable is
#   true (this replaces *_debug libraries). Tests may also link
#   src/tests/debugalloc_on.cc to force it on.
#
# Additionally, the user can choose not to compile cpu-profiler.
set(DEFAULT_BUILD_CPU_PROFILER ON)
set(DEFAULT_BUILD_DEBUGALLOC ON)
set(DEFAULT_BUILD_MINIMAL OFF)

set(DEFAULT_TCMALLOC_ALIGNMENT 16)
set(DEFAULT_EMERGENCY_MALLOC ON)

if(MINGW OR MSVC)
  set(DEFAULT_BUILD_MINIMAL ON)
  set(DEFAULT_BUILD_CPU_PROFILER OFF)
  set(DEFAULT_EMERGENCY_MALLOC OFF)
endif()

# Prefer backtrace() over libunwind on OSX.
if(APPLE)
  set(DEFAULT_ENABLE_BACKTRACE ON)
  set(DEFAULT_ENABLE_LIBUNWIND OFF)
else()
  set(DEFAULT_ENABLE_BACKTRACE OFF)
  set(DEFAULT_ENABLE_LIBUNWIND AUTO)
endif()

# modern Linux and x86-64 or aarch64 for now. aw-backtrace itself is built
# as C++20 (see below) even though the rest of gperftools targets C++17,
# so probe with -std=c++20 too -- otherwise we could default to aw-backtrace
# on a toolchain that has _dl_find_object but can't actually compile it.
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_FLAGS -std=c++20)
check_cxx_source_compiles("
#include <dlfcn.h>
int main() {
#if (!__x86_64__ && !__aarch64__) || !__linux__
#error not defaulting to aw-backtrace here yet
#endif
  struct dl_find_object dlfo;
  auto res = _dl_find_object(reinterpret_cast<void*>(&_dl_find_object), &dlfo);
  return 0;
}"
  GPERFTOOLS_DEFAULT_ENABLE_AW_BACKTRACE)
cmake_pop_check_state()

### ------- Options

if(GPERFTOOLS_IS_TOP_LEVEL)
  # Tests are only built when we're the main project (BUILD_TESTING
  # comes from CTest and is ON by default).
  include(CTest)
  set(GPERFTOOLS_BUILD_TESTS ${BUILD_TESTING})
  # When we're a subproject, follow parent's BUILD_SHARED_LIBS
  # (static by default) instead of creating a global cache entry.
  option(BUILD_SHARED_LIBS "Build using shared libraries" ON)
else()
  set(GPERFTOOLS_BUILD_TESTS OFF)
endif()

option(GPERFTOOLS_BUILD_MINIMAL
  "Build tcmalloc without heap sampling, heap profiler and stack trace capturing"
  ${DEFAULT_BUILD_MINIMAL})

option(GPERFTOOLS_BUILD_CPU_PROFILER "Build cpu-profiler" ${DEFAULT_BUILD_CPU_PROFILER})
# Debug allocator is not supported with windows patching.
cmake_dependent_option(GPERFTOOLS_BUILD_DEBUGALLOC
  "Link debug allocator into tcmalloc (activated by TCMALLOC_DEBUGALLOC environment variable)"
  ${DEFAULT_BUILD_DEBUGALLOC}
  "NOT MINGW;NOT MSVC" OFF)

cmake_dependent_option(GPERFTOOLS_WINDOWS_OVERRIDE
  "MSVC: statically override CRT malloc instead of runtime patching (needs static CRT)"
  OFF "MSVC" OFF)

cmake_dependent_option(GPERFTOOLS_WINDOWS_OVERRIDE_CXX
  "Windows: statically override only C++ operator new/delete instead of runtime patching (needs static C++ runtime)"
  OFF "WIN32" OFF)

# Benchmarks are built along with tests by default.
option(GPERFTOOLS_BUILD_BENCHMARK "Build benchmark" ${GPERFTOOLS_BUILD_TESTS})

option(GPERFTOOLS_ENABLE_STACKTRACE_VIA_BACKTRACE
       "Enable use of backtrace() for stacktrace capturing (may deadlock)"
       ${DEFAULT_ENABLE_BACKTRACE})
set(GPERFTOOLS_ENABLE_LIBUNWIND ${DEFAULT_ENABLE_LIBUNWIND}
  CACHE STRING "Enable libunwind linking (AUTO, ON, OFF)")
set_property(CACHE GPERFTOOLS_ENABLE_LIBUNWIND PROPERTY STRINGS "AUTO" "ON" "OFF")
string(TOUPPER "${GPERFTOOLS_ENABLE_LIBUNWIND}" LIBUNWIND_MODE)
if(NOT LIBUNWIND_MODE STREQUAL "AUTO" AND
   NOT LIBUNWIND_MODE STREQUAL "ON" AND
   NOT LIBUNWIND_MODE STREQUAL "OFF")
  message(FATAL_ERROR
    "Invalid GPERFTOOLS_ENABLE_LIBUNWIND (${GPERFTOOLS_ENABLE_LIBUNWIND}), "
    "expected AUTO, ON, or OFF")
endif()
option(GPERFTOOLS_ENABLE_AW_BACKTRACE
       "Build with aw-backtrace stacktrace capturer (Linux/x86-64 or aarch64 only)"
       ${GPERFTOOLS_DEFAULT_ENABLE_AW_BACKTRACE})
option(GPERFTOOLS_ENABLE_LIBGCC_UNWINDER_BY_DEFAULT
       "Prefer libgcc's _Unwind_Backtrace as default stacktrace capturing method"
       OFF)
option(GPERFTOOLS_INSTALL
       "Install gperftools libraries, headers, and CMake config files"
       ${GPERFTOOLS_IS_TOP_LEVEL})

option(GPERFTOOLS_SIZED_DELETE
       "Sized delete operators (and tc_free_sized) trust passed size; turn off to ignore it"
       ON)
option(GPERFTOOLS_EMERGENCY_MALLOC
       "Build emergency malloc"
       ${DEFAULT_EMERGENCY_MALLOC})

# Disable large allocation report by default.
option(GPERFTOOLS_ENABLE_LARGE_ALLOC_REPORT
       "Report very large allocations to stderr"
       OFF)
# Enable aggressive decommit by default
option(GPERFTOOLS_ENABLE_AGGRESSIVE_DECOMMIT_BY_DEFAULT
       "Enable aggressive decommit by default"
       OFF)
option(GPERFTOOLS_ENABLE_FRAME_POINTERS
       "Compile with -fno-omit-frame-pointer (see INSTALL)"
       OFF)

# "default" leaves the choice to src/common.h: 8K, 16K on arm64 OSX,
# 64K on ppc64.
set(GPERFTOOLS_TCMALLOC_PAGESIZE default
  CACHE STRING "Set the tcmalloc internal page size (KiB)")
set(ALLOWED_PAGE_SIZES default 4 8 16 32 64 128 256)
set_property(CACHE GPERFTOOLS_TCMALLOC_PAGESIZE PROPERTY STRINGS ${ALLOWED_PAGE_SIZES})
set(TCMALLOC_PAGE_SIZE_SHIFT)
if(NOT GPERFTOOLS_TCMALLOC_PAGESIZE IN_LIST ALLOWED_PAGE_SIZES)
  message(WARNING
    "Invalid GPERFTOOLS_TCMALLOC_PAGESIZE (${GPERFTOOLS_TCMALLOC_PAGESIZE}), "
    "using default page size")
elseif(NOT GPERFTOOLS_TCMALLOC_PAGESIZE STREQUAL "default")
  # log2(KiB * 1024)
  set(SHIFT 12)
  foreach(kb IN ITEMS 4 8 16 32 64 128 256)
    if(GPERFTOOLS_TCMALLOC_PAGESIZE STREQUAL kb)
      set(TCMALLOC_PAGE_SIZE_SHIFT ${SHIFT})
    endif()
    math(EXPR SHIFT "${SHIFT} + 1")
  endforeach()
endif()

set(GPERFTOOLS_TCMALLOC_ALIGNMENT ${DEFAULT_TCMALLOC_ALIGNMENT}
  CACHE STRING "Set the tcmalloc allocation alignment")
set_property(CACHE GPERFTOOLS_TCMALLOC_ALIGNMENT PROPERTY STRINGS "8" "16")
if(NOT GPERFTOOLS_TCMALLOC_ALIGNMENT STREQUAL "8" AND
   NOT GPERFTOOLS_TCMALLOC_ALIGNMENT STREQUAL "16")
  message(WARNING
      "Invalid GPERFTOOLS_TCMALLOC_ALIGNMENT (${GPERFTOOLS_TCMALLOC_ALIGNMENT}), "
      "setting to default value (${DEFAULT_TCMALLOC_ALIGNMENT})")
  set(GPERFTOOLS_TCMALLOC_ALIGNMENT ${DEFAULT_TCMALLOC_ALIGNMENT})
endif()
set(TCMALLOC_ALIGN_8BYTES OFF)
if(GPERFTOOLS_TCMALLOC_ALIGNMENT STREQUAL "8")
  set(TCMALLOC_ALIGN_8BYTES ON)
endif()

### ------- Dependencies & system probes

set(WITH_STACK_TRACE OFF)
if(GPERFTOOLS_BUILD_CPU_PROFILER OR NOT GPERFTOOLS_BUILD_MINIMAL)
  set(WITH_STACK_TRACE ON)
endif()

# Probe results are stored in global cache variables by CMake's Check*
# modules, so every probe writes into a GPERFTOOLS_-prefixed cache
# entry to avoid colliding with a parent project. We also reset
# CMAKE_REQUIRED_* (including around find_package(Threads)) so parent
# probe state doesn't leak in.
cmake_push_check_state(RESET)

find_package(Threads REQUIRED)

# Set by libunwind/backtrace detection below. Note, we initialize those,
# since when we're a subproject, we'd otherwise inherit parent's variables
# of the same name.
set(UNWIND_LIBS)
set(USE_LIBUNWIND)

if(WITH_STACK_TRACE AND NOT LIBUNWIND_MODE STREQUAL "OFF")
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(GPERFTOOLS_LIBUNWIND QUIET IMPORTED_TARGET GLOBAL libunwind)
  endif()
  if(GPERFTOOLS_LIBUNWIND_FOUND)
    set(UNWIND_LIBS PkgConfig::GPERFTOOLS_LIBUNWIND)
    set(USE_LIBUNWIND 1)
    message(STATUS "gperftools: using libunwind ${GPERFTOOLS_LIBUNWIND_VERSION} (${GPERFTOOLS_LIBUNWIND_LINK_LIBRARIES})")
  elseif(LIBUNWIND_MODE STREQUAL "ON")
    if(NOT PkgConfig_FOUND)
      message(FATAL_ERROR
        "gperftools: GPERFTOOLS_ENABLE_LIBUNWIND=ON, but pkg-config was not found")
    else()
      message(FATAL_ERROR
        "gperftools: GPERFTOOLS_ENABLE_LIBUNWIND=ON, but libunwind was not found via pkg-config")
    endif()
  else()
    message(STATUS "gperftools: libunwind not found via pkg-config, not using it")
  endif()
endif()

if(WITH_STACK_TRACE AND GPERFTOOLS_ENABLE_STACKTRACE_VIA_BACKTRACE)
  check_symbol_exists("backtrace" "execinfo.h" GPERFTOOLS_HAVE_DECL_BACKTRACE)
  check_function_exists("backtrace" GPERFTOOLS_BACKTRACE_IN_LIBC)
  if(NOT GPERFTOOLS_BACKTRACE_IN_LIBC)
    cmake_push_check_state()
    set(CMAKE_REQUIRED_LIBRARIES execinfo)
    check_function_exists("backtrace" GPERFTOOLS_BACKTRACE_IN_EXECINFO)
    cmake_pop_check_state()
    if(GPERFTOOLS_BACKTRACE_IN_EXECINFO)
      list(INSERT UNWIND_LIBS 0 execinfo)
    endif()
  endif()
endif()

check_c_compiler_flag("-fno-omit-frame-pointer -momit-leaf-frame-pointer" GPERFTOOLS_HAVE_OMIT_LEAF_FP)
check_c_source_compiles("
  #if !(__i386__ || __x86_64__ || __riscv || __aarch64__)
  #error unsupported arch
  #endif
  int main() { return 0; }
  "
  GPERFTOOLS_USE_OMIT_LEAF_FP)

check_cxx_compiler_flag(-fsized-deallocation GPERFTOOLS_HAVE_SIZED_DEALLOCATION)
check_cxx_compiler_flag(-Wthread-safety GPERFTOOLS_HAVE_W_THREAD_SAFETY)

cmake_pop_check_state()

### ------- Global compile & link configuration

# Put our include directories before any inherited from a parent project
# (e.g. so #include "config.h" picks up generic-config/config.h rather
# than a parent project's config.h).
include_directories(BEFORE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/generic-config>
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>)

if(GPERFTOOLS_BUILD_MINIMAL)
  add_compile_definitions(NO_TCMALLOC_SAMPLES)
endif()
if(WITH_STACK_TRACE AND GPERFTOOLS_ENABLE_AW_BACKTRACE)
  add_compile_definitions(BUILD_WITH_AW_BACKTRACE=1)
endif()
if(USE_LIBUNWIND)
  add_compile_definitions(USE_LIBUNWIND=1)
endif()
if(WITH_STACK_TRACE AND GPERFTOOLS_ENABLE_STACKTRACE_VIA_BACKTRACE AND GPERFTOOLS_HAVE_DECL_BACKTRACE)
  add_compile_definitions(HAVE_DECL_BACKTRACE=1)
endif()
if(GPERFTOOLS_ENABLE_LIBGCC_UNWINDER_BY_DEFAULT)
  add_compile_definitions(PREFER_LIBGCC_UNWINDER=1)
endif()
if(NOT GPERFTOOLS_SIZED_DELETE)
  add_compile_definitions(TCMALLOC_DISABLE_SIZED_DELETE=1)
endif()
if(GPERFTOOLS_ENABLE_LARGE_ALLOC_REPORT)
  add_compile_definitions(ENABLE_LARGE_ALLOC_REPORT=1)
endif()
if(GPERFTOOLS_ENABLE_AGGRESSIVE_DECOMMIT_BY_DEFAULT)
  add_compile_definitions(ENABLE_AGGRESSIVE_DECOMMIT_BY_DEFAULT=1)
endif()
if(TCMALLOC_PAGE_SIZE_SHIFT)
  add_compile_definitions(TCMALLOC_PAGE_SIZE_SHIFT=${TCMALLOC_PAGE_SIZE_SHIFT})
endif()
if(TCMALLOC_ALIGN_8BYTES)
  add_compile_definitions(TCMALLOC_ALIGN_8BYTES=1)
endif()

# These are good warnings to turn on by default.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wwrite-strings -Woverloaded-virtual -Wno-sign-compare")
endif()

# Clang's thread safety analysis (see src/base/thread_annotations.h).
if(GPERFTOOLS_HAVE_W_THREAD_SAFETY)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wthread-safety")
endif()

if(GPERFTOOLS_ENABLE_FRAME_POINTERS)
  add_compile_options(-fno-omit-frame-pointer -DFORCED_FRAME_POINTERS)
elseif(GPERFTOOLS_HAVE_OMIT_LEAF_FP AND GPERFTOOLS_USE_OMIT_LEAF_FP)
  add_compile_options(-fno-omit-frame-pointer -momit-leaf-frame-pointer)
endif()

if(GPERFTOOLS_HAVE_SIZED_DEALLOCATION)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsized-deallocation")
endif()

# Default to hidden symbol visibility on non-Windows (matching autotools).
# Public API symbols are marked with PERFTOOLS_DLL_DECL. These variables are
# directory-scoped, so they don't leak to a parent project.
if(NOT WIN32)
  set(CMAKE_C_VISIBILITY_PRESET hidden)
  set(CMAKE_CXX_VISIBILITY_PRESET hidden)
endif()

# Internal pieces are object libraries. Their objects end up inside
# each public library that uses them so static libraries are
# self-contained (libtcmalloc.a / libprofiler.a) and exported targets
# don't refer to internal targets.
if(BUILD_SHARED_LIBS)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  if(WIN32)
    add_compile_definitions(PERFTOOLS_IS_A_DLL=1)
  endif()
elseif(WIN32)
  # Windows needs this when compiling static library code. Consumers
  # get it via INTERFACE compile definitions in gperftools_public_library.
  add_compile_definitions(PERFTOOLS_DLL_DECL= )
endif()

# On Windows (both DLL import libs and static libraries), we need to
# force "core" of tcmalloc to be linked in to activate patching/override.
# We achieve that by telling the linker to require __tcmalloc.
set(TCMALLOC_FLAGS)
if(MINGW)
  list(APPEND TCMALLOC_FLAGS "-Wl,-u__tcmalloc")
endif()
if(MSVC)
  list(APPEND TCMALLOC_FLAGS "/INCLUDE:__tcmalloc")
endif()

set(GPERFTOOLS_SYSTEM_LIBS)
if(MINGW OR MSVC)
  # patch_function uses -lpsapi and spinlock bits use -lsynchronization
  # and -lshlwapi
  set(GPERFTOOLS_SYSTEM_LIBS psapi synchronization shlwapi)
endif()

# Register a public library (tcmalloc or profiler): sets gperftools::<name>
# alias, output/export names, usage requirements, and embeds the given
# internal OBJECT libraries.
set(GPERFTOOLS_PUBLIC_LIBS)
function(gperftools_public_library name)
  set(target gperftools_${name})
  add_library(gperftools::${name} ALIAS ${target})
  set(GPERFTOOLS_PUBLIC_LIBS ${GPERFTOOLS_PUBLIC_LIBS} ${target} PARENT_SCOPE)
  set_target_properties(${target} PROPERTIES
    OUTPUT_NAME ${name}
    EXPORT_NAME ${name})
  target_include_directories(${target} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
  if(WIN32 AND NOT BUILD_SHARED_LIBS)
    # Consumers of static libraries must not see __declspec(dllimport)
    # (see PERFTOOLS_DLL_DECL in src/gperftools/*.h).
    target_compile_definitions(${target} INTERFACE PERFTOOLS_DLL_DECL=)
  endif()
  set(objs ${ARGN})
  list(REMOVE_DUPLICATES objs)
  foreach(dep IN LISTS objs)
    target_sources(${target} PRIVATE $<TARGET_OBJECTS:${dep}>)
  endforeach()
  target_link_libraries(${target} PRIVATE Threads::Threads ${GPERFTOOLS_SYSTEM_LIBS})
endfunction()

### ------- common

add_library(gperftools_common
  OBJECT
  src/base/logging.cc
  src/base/generic_writer.cc
  src/base/sysinfo.cc
  src/base/getenv.cc
  src/base/proc_maps_iterator.cc
  src/base/dynamic_annotations.cc
  src/base/spinlock.cc
  src/base/spinlock_internal.cc)
target_link_libraries(gperftools_common PUBLIC Threads::Threads ${GPERFTOOLS_SYSTEM_LIBS})

add_library(gperftools_low_level_alloc
  OBJECT
  src/base/low_level_alloc.cc)

if(MINGW OR MSVC)
  target_sources(gperftools_common PRIVATE
    src/windows/port.cc
    src/windows/ia32_modrm_map.cc
    src/windows/ia32_opcode_map.cc
    src/windows/mini_disassembler.cc
    src/windows/preamble_patcher.cc
    src/windows/preamble_patcher_with_stub.cc)
endif()

if(GPERFTOOLS_BUILD_TESTS)
  set(TESTS_ENVIRONMENT)
  add_library(gperftools_gtest STATIC vendor/googletest/googletest/src/gtest_main.cc
    vendor/googletest/googletest/src/gtest-assertion-result.cc
    vendor/googletest/googletest/src/gtest-death-test.cc
    vendor/googletest/googletest/src/gtest-filepath.cc
    vendor/googletest/googletest/src/gtest-matchers.cc
    vendor/googletest/googletest/src/gtest-port.cc
    vendor/googletest/googletest/src/gtest-printers.cc
    vendor/googletest/googletest/src/gtest-test-part.cc
    vendor/googletest/googletest/src/gtest-typed-test.cc
    vendor/googletest/googletest/src/gtest.cc)
  target_include_directories(gperftools_gtest PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/googletest/googletest>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/googletest/googletest/include>)

  target_include_directories(gperftools_gtest INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/googletest/googletest/include>)
  target_link_libraries(gperftools_gtest PUBLIC Threads::Threads)

  add_executable(low_level_alloc_unittest
          src/tests/low_level_alloc_unittest.cc)
  target_compile_definitions(low_level_alloc_unittest PRIVATE NO_TCMALLOC_SAMPLES PERFTOOLS_DLL_DECL= )
  target_link_libraries(low_level_alloc_unittest gperftools_low_level_alloc gperftools_common gperftools_gtest)
  add_test(low_level_alloc_unittest low_level_alloc_unittest)
endif()

### ------- stack trace

set(GPERFTOOLS_STACKTRACE_OBJS)
if(WITH_STACK_TRACE)
  ### Making the library
  add_library(gperftools_stacktrace OBJECT
    src/stacktrace.cc
    src/base/elf_mem_image.cc
    src/base/vdso_support.cc)
  target_link_libraries(gperftools_stacktrace PRIVATE ${UNWIND_LIBS})
  list(APPEND GPERFTOOLS_STACKTRACE_OBJS gperftools_stacktrace)

  if(GPERFTOOLS_ENABLE_AW_BACKTRACE)
    # aw-backtrace has .S files. Enable ASM only here, so other
    # configurations (e.g. Windows) don't need an assembler.
    enable_language(ASM)
    # note, deliberately not inheriting the project's global include dirs
    # and defines beyond what aw-backtrace itself needs.
    add_library(gperftools_aw_backtrace OBJECT
      vendor/aw-backtrace/aw-asm-aarch64.S
      vendor/aw-backtrace/aw-asm-x86_64.S
      vendor/aw-backtrace/aw-backtrace.cc
      vendor/aw-backtrace/backtrace-core.cc
      vendor/aw-backtrace/aw-addrcheck.c
      src/stacktrace-aw-backtrace.cc)
    set_target_properties(gperftools_aw_backtrace PROPERTIES
      CXX_STANDARD 20
      CXX_STANDARD_REQUIRED ON
      CXX_EXTENSIONS ON)
    target_include_directories(gperftools_aw_backtrace PRIVATE
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/aw-backtrace/include>)
    target_compile_definitions(gperftools_aw_backtrace PRIVATE AW_RENAME_PREFIX=tcmalloc_)
    target_compile_options(gperftools_aw_backtrace PRIVATE
      -fno-exceptions
      -include ${CMAKE_CURRENT_SOURCE_DIR}/vendor/aw-backtrace/renamings.h)
    list(APPEND GPERFTOOLS_STACKTRACE_OBJS gperftools_aw_backtrace)
  endif()

  if(GPERFTOOLS_BUILD_TESTS)
    add_executable(stacktrace_unittest
      src/tests/stacktrace_unittest.cc
      src/stacktrace.cc
      src/base/elf_mem_image.cc
      src/base/vdso_support.cc)
    target_link_libraries(stacktrace_unittest ${UNWIND_LIBS} gperftools_common gperftools_gtest)
    if(GPERFTOOLS_ENABLE_AW_BACKTRACE)
      target_link_libraries(stacktrace_unittest gperftools_aw_backtrace)
    endif()
    target_compile_definitions(stacktrace_unittest PRIVATE STACKTRACE_IS_TESTED PERFTOOLS_DLL_DECL= )
    add_test(stacktrace_unittest stacktrace_unittest)

    add_executable(check_address_test src/tests/check_address_test.cc)
    target_link_libraries(check_address_test gperftools_common gperftools_gtest)
    add_test(check_address_test check_address_test)
  endif()

endif()

### ------- symbolization (used by debug allocator)

set(GPERFTOOLS_SYMBOLIZE_OBJS)
if(GPERFTOOLS_BUILD_DEBUGALLOC)
  add_library(gperftools_libbacktrace
    OBJECT
    vendor/libbacktrace-integration/file-format.c
    vendor/libbacktrace/dwarf.c
    vendor/libbacktrace/fileline.c
    vendor/libbacktrace/posix.c
    vendor/libbacktrace/sort.c
    vendor/libbacktrace/state.c
    vendor/libbacktrace/read.c)
  target_include_directories(gperftools_libbacktrace BEFORE PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/libbacktrace-integration>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/libbacktrace>)
  add_library(gperftools_symbolize
    OBJECT
    src/symbolize.cc
    vendor/libbacktrace-integration/backtrace-alloc.cc)
  set(GPERFTOOLS_SYMBOLIZE_OBJS gperftools_symbolize gperftools_libbacktrace gperftools_low_level_alloc)
endif()

### ------- tcmalloc (thread-caching malloc)

### Making the library

# Note, MINIMAL_MALLOC_SRC, a "small subset of tcmalloc bits" is used
# for page_heap_test. Which still needs cleanup.
set(MINIMAL_MALLOC_SRC
  src/common.cc
  src/internal_logging.cc
  src/memfs_malloc.cc
  src/mesa-rb-tree.cc
  src/safe_strerror.cc
  src/central_freelist.cc
  src/page_heap.cc
  src/sampler.cc
  src/span.cc
  src/stack_trace_table.cc
  src/static_vars.cc
  src/thread_cache.cc
  src/thread_cache_ptr.cc
  src/malloc_hook.cc
  src/malloc_extension.cc)

if(MINGW OR MSVC)
  list(APPEND MINIMAL_MALLOC_SRC src/windows/system-alloc.cc)
  if(GPERFTOOLS_WINDOWS_OVERRIDE AND GPERFTOOLS_WINDOWS_OVERRIDE_CXX)
    message(FATAL_ERROR "GPERFTOOLS_WINDOWS_OVERRIDE and GPERFTOOLS_WINDOWS_OVERRIDE_CXX are mutually exclusive")
  endif()
  if(GPERFTOOLS_WINDOWS_OVERRIDE)
    # "Override" mode: tcmalloc is linked statically together with
    # static CRT (/MT) and simply defines malloc & friends (plus
    # CRT-internal _malloc_base etc), so that CRT's own heap objects
    # never get pulled in from libucrt.lib.
    if(BUILD_SHARED_LIBS)
      message(FATAL_ERROR "GPERFTOOLS_WINDOWS_OVERRIDE requires -DBUILD_SHARED_LIBS=OFF")
    endif()
    list(APPEND MINIMAL_MALLOC_SRC src/windows/override_functions.cc)
    add_compile_definitions(WIN32_OVERRIDE_ALLOCATORS)
  elseif(GPERFTOOLS_WINDOWS_OVERRIDE_CXX)
    # Same as bazel's windows_mode=override_cxx: we only define C++
    # operator new/delete and leave CRT's malloc alone.
    if(BUILD_SHARED_LIBS)
      message(FATAL_ERROR "GPERFTOOLS_WINDOWS_OVERRIDE_CXX requires -DBUILD_SHARED_LIBS=OFF")
    endif()
    list(APPEND MINIMAL_MALLOC_SRC src/tcmalloc.cc)
    add_compile_definitions(WIN32_OVERRIDE_ALLOCATORS TCMALLOC_OVERRIDE_ONLY_CXX)
  else()
    list(APPEND MINIMAL_MALLOC_SRC src/windows/patch_functions.cc)
  endif()
else()
  list(APPEND MINIMAL_MALLOC_SRC
    src/system-alloc.cc
    src/tcmalloc.cc)
endif()

set(TCMALLOC_SRC ${MINIMAL_MALLOC_SRC})
set(TCMALLOC_DEFINES)
set(TCMALLOC_OBJS)
set(TCMALLOC_LIBS)

if(GPERFTOOLS_BUILD_DEBUGALLOC)
  # Note, debug allocator is not supported with windows patching, so
  # src/tcmalloc.cc is always used here.
  list(APPEND TCMALLOC_SRC src/debugallocation.cc)
  list(APPEND TCMALLOC_DEFINES TCMALLOC_WITH_DEBUGALLOC TCMALLOC_DEBUGALLOC_FROM_ENV)
  list(APPEND TCMALLOC_OBJS ${GPERFTOOLS_SYMBOLIZE_OBJS})
endif()

if(NOT GPERFTOOLS_BUILD_MINIMAL)
  list(APPEND TCMALLOC_SRC
    src/heap-profile-table.cc
    src/heap-profiler.cc
    src/malloc_backtrace.cc)
  if(GPERFTOOLS_EMERGENCY_MALLOC)
    list(APPEND TCMALLOC_SRC src/emergency_malloc.cc)
    list(APPEND TCMALLOC_DEFINES ENABLE_EMERGENCY_MALLOC)
  endif()
  list(APPEND TCMALLOC_OBJS ${GPERFTOOLS_STACKTRACE_OBJS} gperftools_low_level_alloc)
  list(APPEND TCMALLOC_LIBS ${UNWIND_LIBS})
endif()

list(APPEND TCMALLOC_OBJS gperftools_common)

add_library(gperftools_tcmalloc ${TCMALLOC_SRC})
gperftools_public_library(tcmalloc ${TCMALLOC_OBJS})
target_compile_definitions(gperftools_tcmalloc PRIVATE ${TCMALLOC_DEFINES})
target_link_libraries(gperftools_tcmalloc PRIVATE ${TCMALLOC_LIBS})
target_link_options(gperftools_tcmalloc INTERFACE ${TCMALLOC_FLAGS})

### Unittests

if(GPERFTOOLS_BUILD_TESTS)
  add_executable(tcmalloc_unittest
    src/tests/tcmalloc_unittest.cc
    src/tests/testutil.cc)
  target_link_libraries(tcmalloc_unittest gperftools::tcmalloc gperftools_gtest)
  add_test(tcmalloc_unittest tcmalloc_unittest)

  add_executable(tcmalloc_large_unittest
          src/tests/tcmalloc_large_unittest.cc
          src/tests/testutil.cc)
  target_link_libraries(tcmalloc_large_unittest gperftools::tcmalloc Threads::Threads)
  add_test(tcmalloc_large_unittest tcmalloc_large_unittest)

  add_executable(tcmalloc_large_heap_fragmentation_unittest
          src/tests/large_heap_fragmentation_unittest.cc)
  target_link_libraries(
          tcmalloc_large_heap_fragmentation_unittest gperftools::tcmalloc gperftools_gtest)
  add_test(tcmalloc_large_heap_fragmentation_unittest tcmalloc_large_heap_fragmentation_unittest)

  add_executable(addressmap_unittest
          src/tests/addressmap_unittest.cc)
  target_link_libraries(addressmap_unittest gperftools_common gperftools_gtest)
  add_test(addressmap_unittest addressmap_unittest)

  add_executable(system_alloc_unittest src/tests/system-alloc_unittest.cc)
  target_link_libraries(system_alloc_unittest gperftools::tcmalloc gperftools_gtest)
  add_test(system_alloc_unittest system_alloc_unittest)

  if(NOT MINGW AND NOT MSVC)
    add_executable(unique_path_unittest src/tests/unique_path_unittest.cc)
    target_link_libraries(unique_path_unittest gperftools_common gperftools_gtest)
    add_test(unique_path_unittest unique_path_unittest)
  endif()

  add_executable(packed_cache_test src/tests/packed-cache_test.cc src/internal_logging.cc)
  target_compile_definitions(packed_cache_test PRIVATE PERFTOOLS_DLL_DECL= )
  target_link_libraries(packed_cache_test gperftools_common gperftools_gtest)
  add_test(packed_cache_test packed_cache_test)

  add_executable(frag_unittest src/tests/frag_unittest.cc)
  target_link_libraries(frag_unittest gperftools::tcmalloc gperftools_gtest)
  add_test(frag_unittest frag_unittest)

  add_executable(markidle_unittest
          src/tests/markidle_unittest.cc
          src/tests/testutil.cc)
  target_link_libraries(markidle_unittest gperftools::tcmalloc gperftools_gtest)
  add_test(markidle_unittest markidle_unittest)

  add_executable(current_allocated_bytes_test
          src/tests/current_allocated_bytes_test.cc)
  target_link_libraries(current_allocated_bytes_test gperftools::tcmalloc gperftools_gtest)
  add_test(current_allocated_bytes_test current_allocated_bytes_test)

  add_executable(malloc_hook_test
          src/tests/malloc_hook_test.cc
          src/malloc_hook.cc
          src/tests/testutil.cc)
  target_compile_definitions(malloc_hook_test PRIVATE NO_TCMALLOC_SAMPLES PERFTOOLS_DLL_DECL= )
  target_link_libraries(malloc_hook_test gperftools_common gperftools_gtest)
  add_test(malloc_hook_test malloc_hook_test)

  add_executable(malloc_extension_test src/tests/malloc_extension_test.cc)
  target_link_libraries(malloc_extension_test gperftools::tcmalloc gperftools_gtest)
  add_test(malloc_extension_test malloc_extension_test)

  add_executable(malloc_extension_c_test src/tests/malloc_extension_c_test.cc)
  target_link_libraries(malloc_extension_c_test gperftools::tcmalloc gperftools_gtest)
  add_test(malloc_extension_c_test malloc_extension_c_test)

  if(NOT MINGW AND NOT MSVC)
    add_executable(fork_stress_unittest src/tests/fork_stress_unittest.cc)
    target_link_libraries(fork_stress_unittest gperftools::tcmalloc gperftools_gtest)
    add_test(fork_stress_unittest fork_stress_unittest)
  endif()

  if(NOT MINGW AND NOT MSVC AND NOT APPLE)
    add_executable(memalign_unittest src/tests/memalign_unittest.cc src/tests/testutil.cc)
    target_link_libraries(memalign_unittest gperftools::tcmalloc gperftools_gtest)
    add_test(memalign_unittest memalign_unittest)
  endif()

  # page heap test is somewhat special it compiles and links entirety
  # of tcmalloc statically. We'll eventually make it right.
  add_executable(page_heap_test src/tests/page_heap_test.cc ${MINIMAL_MALLOC_SRC})
  target_compile_definitions(page_heap_test PRIVATE NO_TCMALLOC_SAMPLES PERFTOOLS_DLL_DECL= )
  target_link_libraries(page_heap_test gperftools_common gperftools_gtest)
  add_test(page_heap_test page_heap_test)

  add_executable(pagemap_unittest src/tests/pagemap_unittest.cc src/internal_logging.cc)
  target_compile_definitions(pagemap_unittest PRIVATE PERFTOOLS_DLL_DECL= )
  target_link_libraries(pagemap_unittest gperftools_common gperftools_gtest)
  add_test(pagemap_unittest pagemap_unittest)

  add_executable(span_set_test src/tests/span_set_test.cc src/internal_logging.cc src/mesa-rb-tree.cc)
  target_compile_definitions(span_set_test PRIVATE PERFTOOLS_DLL_DECL= )
  target_link_libraries(span_set_test gperftools_common gperftools_gtest)
  add_test(span_set_test span_set_test)

  add_executable(safe_strerror_test src/tests/safe_strerror_test.cc src/safe_strerror.cc)
  target_link_libraries(safe_strerror_test gperftools_common gperftools_gtest)
  add_test(safe_strerror_test safe_strerror_test)

  add_executable(cleanup_test src/tests/cleanup_test.cc)
  target_link_libraries(cleanup_test gperftools_gtest)
  add_test(cleanup_test cleanup_test)

  add_executable(function_ref_test src/tests/function_ref_test.cc)
  target_link_libraries(function_ref_test gperftools_gtest)
  add_test(function_ref_test function_ref_test)

  add_executable(generic_writer_test src/tests/generic_writer_test.cc)
  target_link_libraries(generic_writer_test gperftools_common gperftools_gtest)
  add_test(generic_writer_test generic_writer_test)

  add_executable(proc_maps_iterator_test src/tests/proc_maps_iterator_test.cc)
  target_link_libraries(proc_maps_iterator_test gperftools_common gperftools_gtest)
  add_test(proc_maps_iterator_test proc_maps_iterator_test)

  add_executable(for_each_line_test src/tests/for_each_line_test.cc)
  target_link_libraries(for_each_line_test gperftools_common gperftools_gtest)
  add_test(for_each_line_test for_each_line_test)

  add_executable(realloc_unittest src/tests/realloc_unittest.cc)
  target_link_libraries(realloc_unittest gperftools::tcmalloc gperftools_gtest)
  add_test(realloc_unittest realloc_unittest)

  add_executable(stack_trace_table_test
    src/tests/stack_trace_table_test.cc
    src/stack_trace_table.cc
    src/internal_logging.cc)
  target_compile_definitions(stack_trace_table_test PRIVATE STACK_TRACE_TABLE_IS_TESTED PERFTOOLS_DLL_DECL= )
  target_link_libraries(stack_trace_table_test gperftools_common gperftools_gtest)
  add_test(stack_trace_table_test stack_trace_table_test)

  add_executable(thread_dealloc_unittest
          src/tests/thread_dealloc_unittest.cc
          src/tests/testutil.cc)
  target_link_libraries(thread_dealloc_unittest gperftools::tcmalloc Threads::Threads)
  add_test(thread_dealloc_unittest thread_dealloc_unittest)

  add_executable(min_per_thread_cache_size_test src/tests/min_per_thread_cache_size_test.cc)
  target_link_libraries(min_per_thread_cache_size_test gperftools::tcmalloc gperftools_gtest)
  add_test(min_per_thread_cache_size_test min_per_thread_cache_size_test)

  # preamble_patcher_test needs shortproc.asm, which is amd64-only
  # MASM (ml64). PreamblePatcher itself lives in the `gperftools_common` library.
  if(MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    enable_language(ASM_MASM)

    add_executable(preamble_patcher_test
      src/windows/preamble_patcher_test.cc
      src/windows/shortproc.asm)
    # shortproc.asm uses `IFNDEF AMD64` to skip the .MODEL directive
    # that ml64 doesn't accept.
    set_source_files_properties(src/windows/shortproc.asm PROPERTIES
      COMPILE_DEFINITIONS AMD64)
    target_compile_definitions(preamble_patcher_test PRIVATE PERFTOOLS_DLL_DECL= )
    target_link_libraries(preamble_patcher_test gperftools_common)
    add_test(preamble_patcher_test preamble_patcher_test)
  endif()

  ### Tests of heap sampling and heap profiler

  if(NOT GPERFTOOLS_BUILD_MINIMAL)
    add_executable(sampler_test src/tests/sampler_test.cc
      src/sampler.cc
      src/base/spinlock.cc
      src/base/spinlock_internal.cc
      src/base/sysinfo.cc
      src/base/getenv.cc
      src/base/logging.cc)
    target_link_libraries(sampler_test gperftools_gtest)
    add_test(sampler_test sampler_test)

    add_executable(posix_testutil_test src/tests/posix_testutil_test.cc src/tests/posix_testutil.cc)
    target_link_libraries(posix_testutil_test gperftools_gtest)
    add_test(posix_testutil_test posix_testutil_test)

    # These unittests often need to run binaries.  They're in the current dir
    list(APPEND TESTS_ENVIRONMENT BINDIR=.)
    set(SAMPLING_TEST_SOURCES src/tests/sampling_test.cc src/tests/posix_testutil.cc)
    add_executable(sampling_test ${SAMPLING_TEST_SOURCES})
    target_link_libraries(sampling_test gperftools::tcmalloc)
    add_test(sampling_test sampling_test)

    add_executable(heap-profiler_unittest src/tests/heap-profiler_unittest.cc src/tests/posix_testutil.cc)
    target_link_libraries(heap-profiler_unittest gperftools::tcmalloc gperftools_gtest)
    add_test(heap-profiler_unittest heap-profiler_unittest)
  endif()

  ### Tests with debug allocator activated
  #
  # Programs that link src/tests/debugalloc_on.cc run with debug
  # allocator activated (see that file).

  if(GPERFTOOLS_BUILD_DEBUGALLOC)
    add_executable(tcmalloc_debug_unittest
      src/tests/tcmalloc_unittest.cc src/tests/testutil.cc src/tests/debugalloc_on.cc)
    target_link_libraries(tcmalloc_debug_unittest gperftools::tcmalloc gperftools_gtest)
    add_test(tcmalloc_debug_unittest tcmalloc_debug_unittest)

    add_executable(malloc_extension_debug_test
      src/tests/malloc_extension_test.cc src/tests/debugalloc_on.cc)
    target_link_libraries(malloc_extension_debug_test gperftools::tcmalloc gperftools_gtest)
    add_test(malloc_extension_debug_test malloc_extension_debug_test)

    if(NOT APPLE)
      add_executable(memalign_debug_unittest
        src/tests/memalign_unittest.cc src/tests/testutil.cc src/tests/debugalloc_on.cc)
      target_link_libraries(memalign_debug_unittest gperftools::tcmalloc gperftools_gtest)
      add_test(memalign_debug_unittest memalign_debug_unittest)
    endif()

    add_executable(realloc_debug_unittest
      src/tests/realloc_unittest.cc src/tests/debugalloc_on.cc)
    target_link_libraries(realloc_debug_unittest gperftools::tcmalloc gperftools_gtest)
    add_test(realloc_debug_unittest realloc_debug_unittest)

    # Note, in minimal configuration tcmalloc doesn't capture stack
    # traces, and debugallocation_test skips tests that check them.
    add_executable(debugallocation_test
      src/tests/debugallocation_test.cc src/tests/debugalloc_on.cc)
    target_link_libraries(debugallocation_test gperftools::tcmalloc gperftools_gtest)
    add_test(debugallocation_test debugallocation_test)

    # Same, but with debug allocator activated via the real
    # environment variable. Note, unlike tcmalloc_unittest,
    # debugallocation_test fails if debug allocator isn't active.
    add_executable(debugallocation_via_env_test src/tests/debugallocation_test.cc)
    target_link_libraries(debugallocation_via_env_test gperftools::tcmalloc gperftools_gtest)
    add_test(debugallocation_via_env_test debugallocation_via_env_test)
    set_property(TEST debugallocation_via_env_test
      APPEND PROPERTY ENVIRONMENT TCMALLOC_DEBUGALLOC=1)

    if(NOT GPERFTOOLS_BUILD_MINIMAL)
      add_executable(sampling_debug_test ${SAMPLING_TEST_SOURCES} src/tests/debugalloc_on.cc)
      target_link_libraries(sampling_debug_test gperftools::tcmalloc)
      add_test(sampling_debug_test sampling_debug_test)

      add_executable(heap-profiler_debug_unittest
        src/tests/heap-profiler_unittest.cc src/tests/posix_testutil.cc src/tests/debugalloc_on.cc)
      target_link_libraries(heap-profiler_debug_unittest gperftools::tcmalloc gperftools_gtest)
      add_test(heap-profiler_debug_unittest heap-profiler_debug_unittest)
    endif()
  endif()
endif()

if(GPERFTOOLS_BUILD_BENCHMARK)
  add_library(gperftools_run_benchmark STATIC benchmark/run_benchmark.cc)

  add_executable(malloc_bench benchmark/malloc_bench.cc)
  target_link_libraries(malloc_bench gperftools::tcmalloc gperftools_run_benchmark)

  if(GPERFTOOLS_BUILD_DEBUGALLOC)
    add_executable(malloc_bench_debug benchmark/malloc_bench.cc src/tests/debugalloc_on.cc)
    target_link_libraries(malloc_bench_debug gperftools::tcmalloc gperftools_run_benchmark)
  endif()

  add_executable(binary_trees benchmark/binary_trees.cc)
  target_link_libraries(binary_trees gperftools::tcmalloc)
endif()

### ------- CPU profiler
if(GPERFTOOLS_BUILD_CPU_PROFILER)

  add_library(gperftools_profiler
      src/profiler.cc
      src/profile-handler.cc
      src/profiledata.cc)
  gperftools_public_library(profiler ${GPERFTOOLS_STACKTRACE_OBJS} gperftools_common)
  target_link_libraries(gperftools_profiler PRIVATE ${UNWIND_LIBS})

  if(GPERFTOOLS_BUILD_TESTS)
    add_executable(getpc_test src/tests/getpc_test.cc)
    add_test(getpc_test getpc_test)

    add_executable(profiledata_unittest
      src/tests/profiledata_unittest.cc src/profiledata.cc)
    target_link_libraries(profiledata_unittest ${GPERFTOOLS_STACKTRACE_OBJS} ${UNWIND_LIBS} gperftools_common gperftools_gtest)
    add_test(profiledata_unittest profiledata_unittest)

    add_executable(profile_handler_unittest
      src/tests/profile-handler_unittest.cc src/profile-handler.cc)
    target_link_libraries(profile_handler_unittest ${GPERFTOOLS_STACKTRACE_OBJS} ${UNWIND_LIBS} gperftools_common gperftools_gtest)
    add_test(profile_handler_unittest profile_handler_unittest)

    add_test(NAME profiler_unittest.sh
            COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/src/tests/profiler_unittest.sh")

    add_executable(profiler_unittest src/tests/profiler_unittest.cc
            src/tests/testutil.h src/tests/testutil.cc)
    target_link_libraries(profiler_unittest PRIVATE gperftools::profiler Threads::Threads)

    if(NOT GPERFTOOLS_BUILD_MINIMAL)
      add_executable(tcmalloc_and_profiler_libs_test
        src/tests/tcmalloc_and_profiler_libs_test.cc)
      target_link_libraries(tcmalloc_and_profiler_libs_test gperftools::tcmalloc gperftools::profiler)
      add_test(tcmalloc_and_profiler_libs_test tcmalloc_and_profiler_libs_test)
    endif()
  endif()
endif()

if(GPERFTOOLS_BUILD_TESTS)
  get_directory_property(tests TESTS)
  if(TESTS_ENVIRONMENT)
    foreach(test IN LISTS tests)
      set_property(TEST ${test} APPEND PROPERTY ENVIRONMENT "${TESTS_ENVIRONMENT}")
    endforeach()
  endif()
endif()

### ------- install

if(GPERFTOOLS_INSTALL)
  include(CMakePackageConfigHelpers)
  set(GPERFTOOLS_CMAKE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/gperftools)

  install(TARGETS ${GPERFTOOLS_PUBLIC_LIBS} EXPORT gperftoolsTargets)

  if(MSVC AND BUILD_SHARED_LIBS)
    foreach(target IN LISTS GPERFTOOLS_PUBLIC_LIBS)
      install(FILES $<TARGET_PDB_FILE:${target}> DESTINATION ${CMAKE_INSTALL_BINDIR} OPTIONAL)
    endforeach()
  endif()

  install(FILES
    src/gperftools/heap-profiler.h
    src/gperftools/malloc_extension.h
    src/gperftools/malloc_extension_c.h
    src/gperftools/malloc_hook.h
    src/gperftools/malloc_hook_c.h
    src/gperftools/nallocx.h
    src/gperftools/profiler.h
    src/gperftools/stacktrace.h
    src/gperftools/tcmalloc.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/gperftools)

  if(NOT BUILD_SHARED_LIBS AND USE_LIBUNWIND)
    set(GPERFTOOLS_EXPORT_NEEDS_LIBUNWIND ON)
  else()
    set(GPERFTOOLS_EXPORT_NEEDS_LIBUNWIND OFF)
  endif()

  install(EXPORT gperftoolsTargets
    NAMESPACE gperftools::
    DESTINATION ${GPERFTOOLS_CMAKE_DIR})
  configure_file(cmake/gperftoolsConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/gperftoolsConfig.cmake @ONLY)
  write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/gperftoolsConfigVersion.cmake
    COMPATIBILITY SameMajorVersion)
  install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/gperftoolsConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/gperftoolsConfigVersion.cmake
    DESTINATION ${GPERFTOOLS_CMAKE_DIR})
endif()
