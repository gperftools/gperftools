cmake_minimum_required(VERSION 3.15...3.31)

# Please note that cmake support is less complete than autotools
# one. Autotools-based build is the primary build for now.

project(gperftools VERSION 2.19.3 LANGUAGES C CXX
        DESCRIPTION "Performance tools for C++"
        HOMEPAGE_URL https://github.com/gperftools/gperftools)

# Are we the main project, or are we included via add_subdirectory
# or FetchContent? (PROJECT_IS_TOP_LEVEL needs cmake 3.21)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  set(gperftools_is_top_level ON)
else()
  set(gperftools_is_top_level OFF)
endif()

# Backwards compatibility: options used to be named gperftools_<name>
# (lowercase), now they're GPERFTOOLS_<NAME>. Old names given on the
# command line (or found in an existing cache) are moved to new ones,
# with a deprecation warning. TODO: remove this after a few releases.
foreach(type IN ITEMS BOOL STRING)
  if(type STREQUAL BOOL)
    set(old_names
      build_benchmark
      build_minimal
      emergency_malloc
      enable_aggressive_decommit_by_default
      enable_aw_backtrace
      enable_broken_install_targets
      enable_frame_pointers
      enable_large_alloc_report
      enable_libgcc_unwinder_by_default
      enable_libunwind
      enable_stacktrace_via_backtrace
      sized_delete
      windows_override)
  else()
    set(old_names
      tcmalloc_alignment
      tcmalloc_pagesize)
  endif()
  foreach(name IN LISTS old_names)
    if(DEFINED gperftools_${name})
      string(TOUPPER "GPERFTOOLS_${name}" new_name)
      message(DEPRECATION "gperftools_${name} is deprecated, use ${new_name} instead")
      set(${new_name} "${gperftools_${name}}" CACHE ${type} "" FORCE)
      unset(gperftools_${name} CACHE)
      unset(gperftools_${name})
    endif()
  endforeach()
endforeach()

# Default to RelWithDebInfo, but only when we're the main project and
# the generator is single-config. Never override a user's choice.
get_property(gperftools_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(gperftools_is_top_level AND NOT gperftools_multi_config AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Choose the build type" FORCE)
endif()

# The user can choose not to compile in the heap-profiler, or the
# cpu-profiler.  There's also the possibility for a 'fully minimal'
# compile, which leaves out the stacktrace code as well.  By default,
# we include all of these that the target system supports.
set(DEFAULT_BUILD_CPU_PROFILER ON)
set(DEFAULT_BUILD_HEAP_PROFILER ON)
set(DEFAULT_BUILD_DEBUGALLOC ON)
set(DEFAULT_BUILD_MINIMAL OFF)

set(DEFAULT_TCMALLOC_ALIGNMENT 16)

if(MINGW OR MSVC)
  set(DEFAULT_BUILD_MINIMAL ON)
  set(DEFAULT_BUILD_DEBUGALLOC OFF)
elseif(CYGWIN)
  set(DEFAULT_BUILD_CPU_PROFILER OFF)
endif()

include(CheckCCompilerFlag)
include(CheckCXXCompilerFlag)
include(CheckCSourceCompiles)
include(CheckCXXSourceCompiles)
include(CheckFunctionExists)
include(CheckIncludeFile)
include(CheckLibraryExists)
include(CheckSymbolExists)
include(CheckTypeSize)
include(CheckVariableExists)
include(CMakeDependentOption)
include(CTest)

option(BUILD_SHARED_LIBS "Build using shared libraries" ON)

list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
include(DefineTargetVariables)

define_target_variables()

# Currently only backtrace works on s390.
if(s390 OR OSX)
  set(default_enable_libunwind OFF)
  set(default_enable_backtrace ON)
else()
  set(default_enable_libunwind ON)
  set(default_enable_backtrace OFF)
endif()

# modern Linux and x86-64 or aarch64 for now. aw-backtrace itself is built
# as C++20 (see below) even though the rest of gperftools targets C++17,
# so probe with -std=c++20 too -- otherwise we could default to aw-backtrace
# on a toolchain that has _dl_find_object but can't actually compile it.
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
  default_enable_aw_backtrace)
set(CMAKE_REQUIRED_FLAGS)

# Disable libunwind linking on ppc64 by default.
if(PPC64)
  set(default_enable_libunwind OFF)
  set(default_tcmalloc_pagesize 64)
else()
  if(PPC)
    set(default_enable_libunwind OFF)
  else()
    set(default_enable_libunwind ON)
  endif()
  set(default_tcmalloc_pagesize 8)
endif()

option(
        GPERFTOOLS_BUILD_MINIMAL
        "Build only tcmalloc-minimal (and maybe tcmalloc-minimal-debug)"
        ${DEFAULT_BUILD_MINIMAL})

cmake_dependent_option(
  GPERFTOOLS_BUILD_CPU_PROFILER "Build cpu-profiler" ${DEFAULT_BUILD_CPU_PROFILER}
  "NOT GPERFTOOLS_BUILD_MINIMAL" OFF)
cmake_dependent_option(
  GPERFTOOLS_BUILD_HEAP_PROFILER "Build heap-profiler" ${DEFAULT_BUILD_HEAP_PROFILER}
  "NOT GPERFTOOLS_BUILD_MINIMAL" OFF)
cmake_dependent_option(
  GPERFTOOLS_BUILD_DEBUGALLOC "Build debugalloc" ${DEFAULT_BUILD_DEBUGALLOC}
  "NOT GPERFTOOLS_BUILD_MINIMAL" OFF)
if(GPERFTOOLS_BUILD_MINIMAL)
  set(GPERFTOOLS_BUILD_CPU_PROFILER OFF)
  set(GPERFTOOLS_BUILD_HEAP_PROFILER OFF)
endif()

cmake_dependent_option(
  GPERFTOOLS_WINDOWS_OVERRIDE
  "MSVC: statically override CRT malloc instead of runtime patching (needs static CRT)"
  OFF "MSVC" OFF)

# Benchmarks are built along with tests by default.
option(GPERFTOOLS_BUILD_BENCHMARK "Build benchmark" ${BUILD_TESTING})

option(GPERFTOOLS_ENABLE_STACKTRACE_VIA_BACKTRACE
       "Enable use of backtrace() for stacktrace capturing (may deadlock)"
       ${default_enable_backtrace})
option(GPERFTOOLS_ENABLE_LIBUNWIND
       "Enable libunwind linking"
       ${default_enable_libunwind})
option(GPERFTOOLS_ENABLE_AW_BACKTRACE
       "Build with aw-backtrace stacktrace capturer (Linux/x86-64 or aarch64 only)"
       ${default_enable_aw_backtrace})

set(enable_backtrace ${GPERFTOOLS_ENABLE_STACKTRACE_VIA_BACKTRACE})
set(enable_libunwind ${GPERFTOOLS_ENABLE_LIBUNWIND})
set(BUILD_WITH_AW_BACKTRACE ${GPERFTOOLS_ENABLE_AW_BACKTRACE})

option(GPERFTOOLS_ENABLE_LIBGCC_UNWINDER_BY_DEFAULT
       "Prefer libgcc's _Unwind_Backtrace as default stacktrace capturing method"
       OFF)
set(PREFER_LIBGCC_UNWINDER ${GPERFTOOLS_ENABLE_LIBGCC_UNWINDER_BY_DEFAULT})

option(GPERFTOOLS_ENABLE_BROKEN_INSTALL_TARGETS
       "Install .so/.a libraries produced by this project"
       OFF)

set(GPERFTOOLS_TCMALLOC_PAGESIZE ${default_tcmalloc_pagesize}
  CACHE STRING "Set the tcmalloc internal page size")
set(allowed_page_sizes 4 8 16 32 64 128 256)
set_property(CACHE GPERFTOOLS_TCMALLOC_PAGESIZE PROPERTY STRINGS ${allowed_page_sizes})
if(NOT GPERFTOOLS_TCMALLOC_PAGESIZE IN_LIST allowed_page_sizes)
  message(WARNING
    "Invalid GPERFTOOLS_TCMALLOC_PAGESIZE (${GPERFTOOLS_TCMALLOC_PAGESIZE}), "
    "setting to default value (${default_tcmalloc_pagesize})")
  set(GPERFTOOLS_TCMALLOC_PAGESIZE ${default_tcmalloc_pagesize})
endif()
if (GPERFTOOLS_TCMALLOC_PAGESIZE EQUAL 4)
  set(TCMALLOC_PAGE_SIZE_SHIFT 12)
elseif(GPERFTOOLS_TCMALLOC_PAGESIZE EQUAL 8)
  # default page size
elseif(GPERFTOOLS_TCMALLOC_PAGESIZE EQUAL 16)
  set(TCMALLOC_PAGE_SIZE_SHIFT 14)
elseif(GPERFTOOLS_TCMALLOC_PAGESIZE EQUAL 32)
  set(TCMALLOC_PAGE_SIZE_SHIFT 15)
elseif(GPERFTOOLS_TCMALLOC_PAGESIZE EQUAL 64)
  set(TCMALLOC_PAGE_SIZE_SHIFT 16)
elseif(GPERFTOOLS_TCMALLOC_PAGESIZE EQUAL 128)
  set(TCMALLOC_PAGE_SIZE_SHIFT 17)
elseif(GPERFTOOLS_TCMALLOC_PAGESIZE EQUAL 256)
  set(TCMALLOC_PAGE_SIZE_SHIFT 18)
else()
  message(WARNING
  "${GPERFTOOLS_TCMALLOC_PAGESIZE}K size not supported, using default tcmalloc page size.")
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
if(GPERFTOOLS_TCMALLOC_ALIGNMENT STREQUAL "8")
  set(TCMALLOC_ALIGN_8BYTES ON)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)

# AX_C___ATTRIBUTE__
check_c_source_compiles("#include <stdlib.h>
                         static void foo(void) __attribute__ ((unused));
                         void foo(void) { exit(1); }
                         int main() { return 0; }"
        HAVE___ATTRIBUTE__)

check_c_source_compiles("#include <stdlib.h>
                        void foo(void) __attribute__((aligned(128)));
                        void foo(void) { exit(1); }
                        int main() { return 0; }"
        HAVE___ATTRIBUTE__ALIGNED_FN)

check_function_exists("sbrk" HAVE_SBRK) # for tcmalloc to get memory
check_function_exists("geteuid" HAVE_GETEUID) # for turning off services when run as root
check_include_file("features.h" HAVE_FEATURES_H) # for vdso_support.h, Where __GLIBC__ is defined
check_include_file("malloc.h" HAVE_MALLOC_H) # some systems define stuff there, others not
check_include_file("glob.h" HAVE_GLOB_H) # for heap-profile-table (cleaning up profiles)
check_include_file("execinfo.h" HAVE_EXECINFO_H) # for stacktrace
check_include_file("sched.h" HAVE_SCHED_H) # for being nice in our spinlock code
check_include_file("sys/syscall.h" HAVE_SYS_SYSCALL_H)
check_include_file("fcntl.h" HAVE_FCNTL_H) # for tcmalloc_unittest
check_include_file("sys/cdefs.h" HAVE_SYS_CDEFS_H) # Where glibc defines __THROW

check_include_file("sys/ucontext.h" HAVE_SYS_UCONTEXT_H)
check_include_file("ucontext.h" HAVE_UCONTEXT_H)
check_include_file("cygwin/signal.h" HAVE_CYGWIN_SIGNAL_H) # ucontext on cywgin
check_include_file("asm/ptrace.h" HAVE_ASM_PTRACE_H) # get ptrace macros, e.g. PT_NIP

check_include_file("unistd.h" HAVE_UNISTD_H)
# We also need <ucontext.h>/<sys/ucontext.h>, but we get those from
# AC_PC_FROM_UCONTEXT, below.

# We override a lot of memory allocation routines, not all of which are
# standard.  For those the system doesn't declare, we'll declare ourselves.
set(CMAKE_REQUIRED_DEFINITIONS -D_XOPEN_SOURCE=600)
check_symbol_exists("posix_memalign" "stdlib.h;malloc.h" HAVE_DECL_POSIX_MEMALIGN)
check_symbol_exists("memalign" "stdlib.h;malloc.h" HAVE_DECL_MEMALIGN)
check_symbol_exists("valloc" "stdlib.h;malloc.h" HAVE_DECL_VALLOC)
check_symbol_exists("pvalloc" "stdlib.h;malloc.h" HAVE_DECL_PVALLOC)
set(CMAKE_REQUIRED_DEFINITIONS)

# Set by libunwind detection below. Note, we initialize those, since
# when we're a subproject, we'd otherwise inherit parent's variables
# of the same name.
set(unwind_libs)
set(will_use_libunwind OFF)
set(USE_LIBUNWIND)
set(HAVE_LIBUNWIND_H 0)

# We hardcode HAVE_MMAP to 1. There are no interesting systems anymore
# without functional mmap. And our windows (except mingw) builds
# aren't using autoconf. So we keep HAVE_MMAP define, but only to
# distingush windows and rest.
if(NOT WIN32)
  set(HAVE_MMAP 1)
endif()

if(GPERFTOOLS_ENABLE_LIBUNWIND)
  # find_path/find_library (unlike check_include_file) look into
  # CMAKE_PREFIX_PATH etc, so libunwind from e.g. vcpkg is found.
  # Their results are (global) cache entries, so they're prefixed.
  # Users can also set them to point us to specific libunwind.
  find_path(GPERFTOOLS_LIBUNWIND_INCLUDE_DIR libunwind.h)
  find_library(GPERFTOOLS_LIBUNWIND_LIBRARY NAMES unwind)
  mark_as_advanced(GPERFTOOLS_LIBUNWIND_INCLUDE_DIR GPERFTOOLS_LIBUNWIND_LIBRARY)
  if(GPERFTOOLS_LIBUNWIND_INCLUDE_DIR AND GPERFTOOLS_LIBUNWIND_LIBRARY)
    check_library_exists(
      unwind backtrace ${GPERFTOOLS_LIBUNWIND_LIBRARY} gperftools_have_libunwind)
  endif()
  if(gperftools_have_libunwind)
    set(HAVE_LIBUNWIND_H 1)
    include_directories(${GPERFTOOLS_LIBUNWIND_INCLUDE_DIR})
    set(unwind_libs ${GPERFTOOLS_LIBUNWIND_LIBRARY})
    set(will_use_libunwind ON)
    set(USE_LIBUNWIND 1)
    message(STATUS "gperftools: using libunwind: ${GPERFTOOLS_LIBUNWIND_LIBRARY}")
  else()
    message(STATUS "gperftools: libunwind not found, not using it")
  endif()
endif()

check_c_compiler_flag("-fno-omit-frame-pointer -momit-leaf-frame-pointer" have_omit_leaf_fp)
check_c_source_compiles("
  #if !(__i386__ || __x86_64__ || __riscv || __aarch64__)
  #error unsupported arch
  #endif
  int main() { return 0; }
  "
  use_omit_leaf_fp)

if (use_omit_leaf_fp)
  add_compile_options(-fno-omit-frame-pointer -momit-leaf-frame-pointer)
endif()

option(GPERFTOOLS_SIZED_DELETE
       "Sized delete operators (and tc_free_sized) trust passed size; turn off to ignore it"
       ON)
if(GPERFTOOLS_SIZED_DELETE)
  set(ENABLE_SIZED_DELETE 1)
endif()

check_cxx_compiler_flag(-fsized-deallocation have_sized_deallocation)

check_cxx_source_compiles("
  #include <unwind.h>
  int main()
  {
#if __APPLE__ || __FreeBSD__
#error OSX _Unwind_Backtrace recurses back to malloc
#endif
    &_Unwind_Backtrace;
    return 0;
  }"
  HAVE_UNWIND_BACKTRACE)

check_cxx_source_compiles("
#include <cxxabi.h>
int main() {
  &__cxxabiv1::__cxa_demangle;
}"
  HAVE_CXA_DEMANGLE)

if(enable_backtrace)
  set(default_emergency_malloc ON)
else()
  set(default_emergency_malloc OFF)
endif()

if(will_use_libunwind AND ARM)
  set(default_emergency_malloc ON)
endif()

option(GPERFTOOLS_EMERGENCY_MALLOC
       "Build emergency malloc"
       ${default_emergency_malloc})

check_c_source_compiles(
  "int main() { return __builtin_expect(main != 0, 1); }"
  HAVE_BUILTIN_EXPECT)

if(enable_backtrace)
  check_symbol_exists("backtrace" "execinfo.h" HAVE_DECL_BACKTRACE)
  check_function_exists("backtrace" backtrace_exists)
  if(NOT backtrace_exists)
    set(CMAKE_REQUIRED_LIBRARIES execinfo)
    check_function_exists("backtrace" backtrace_exists)
    set(CMAKE_REQUIRED_LIBRARIES)
    if(backtrace_exists)
      list(INSERT unwind_libs 0 execinfo)
    endif()
  endif()
endif()

find_package(Threads REQUIRED)
link_libraries(Threads::Threads)

check_variable_exists("program_invocation_name" HAVE_PROGRAM_INVOCATION_NAME)

if(LINUX)
  check_c_source_compiles("
    #include <signal.h>
    #include <time.h>
    int main() { return SIGEV_THREAD_ID || CLOCK_THREAD_CPUTIME_ID; }"
    HAVE_LINUX_SIGEV_THREAD_ID)
endif()

# Disable large allocation report by default.
option(GPERFTOOLS_ENABLE_LARGE_ALLOC_REPORT
      "Report very large allocations to stderr"
      OFF)
set(ENABLE_LARGE_ALLOC_REPORT ${GPERFTOOLS_ENABLE_LARGE_ALLOC_REPORT})

# Enable aggressive decommit by default
option(GPERFTOOLS_ENABLE_AGGRESSIVE_DECOMMIT_BY_DEFAULT
      "Enable aggressive decommit by default"
      OFF)
set(ENABLE_AGGRESSIVE_DECOMMIT_BY_DEFAULT ${GPERFTOOLS_ENABLE_AGGRESSIVE_DECOMMIT_BY_DEFAULT})


configure_file(cmake/config.h.in ${CMAKE_CURRENT_BINARY_DIR}/config.h @ONLY)

if(GPERFTOOLS_BUILD_CPU_PROFILER OR
   GPERFTOOLS_BUILD_HEAP_PROFILER)
  set(WITH_STACK_TRACE ON)
endif()

include_directories($<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/>)
# This is so we can #include <gperftools/foo>
include_directories($<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>)

if(NOT WITH_STACK_TRACE)
  add_compile_definitions(NO_TCMALLOC_SAMPLES)
endif()

# These are good warnings to turn on by default.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wwrite-strings -Woverloaded-virtual -Wno-sign-compare")
endif()

if(have_sized_deallocation)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsized-deallocation")
endif()

option(
  GPERFTOOLS_ENABLE_FRAME_POINTERS
  "Compile with -fno-omit-frame-pointer (see INSTALL)"
  OFF)

if(GPERFTOOLS_ENABLE_FRAME_POINTERS)
  add_compile_options(-fno-omit-frame-pointer -DFORCED_FRAME_POINTERS)
endif()

# On windows when building static library, due to patching, we need to
#  force "core" of tcmalloc to be linked in to activate patching etc. We
#  achieve that by telling linker to assume __tcmalloc is not defined.
set(TCMALLOC_FLAGS)
if(MINGW)
  list(APPEND TCMALLOC_FLAGS "-Wl,-u__tcmalloc")
endif()
if(MSVC)
  list(APPEND TCMALLOC_FLAGS "/INCLUDE:__tcmalloc")
endif()

add_library(common
  STATIC
  src/base/logging.cc
  src/base/generic_writer.cc
  src/base/sysinfo.cc
  src/base/getenv.cc
  src/base/proc_maps_iterator.cc
  src/base/dynamic_annotations.cc
  src/base/spinlock.cc
  src/base/spinlock_internal.cc)

add_library(low_level_alloc
  STATIC
  src/base/low_level_alloc.cc)

if(BUILD_SHARED_LIBS)
  set_property(TARGET common
               PROPERTY POSITION_INDEPENDENT_CODE ON)
  set_property(TARGET low_level_alloc
               PROPERTY POSITION_INDEPENDENT_CODE ON)
else()
  # windows needs this. Doesn't hurt others.
  #
  # TODO: make sure we do something with headers. If/when someone uses
  #  statically built tcmalloc_minimal.lib downstream, they need to see
  #  PERFTOOLS_DLL_DECL set to nothing as well.
  add_compile_definitions(PERFTOOLS_DLL_DECL= )
endif()

set(SYSTEM_ALLOC_CC src/system-alloc.cc)
set(TCMALLOC_CC src/tcmalloc.cc)

if(MINGW OR MSVC)
target_sources(common PRIVATE
  src/windows/port.cc
  src/windows/ia32_modrm_map.cc
  src/windows/ia32_opcode_map.cc
  src/windows/mini_disassembler.cc
  src/windows/preamble_patcher.cc
  src/windows/preamble_patcher_with_stub.cc)

set(SYSTEM_ALLOC_CC src/windows/system-alloc.cc)
if(GPERFTOOLS_WINDOWS_OVERRIDE)
  # "Override" mode: tcmalloc is linked statically together with
  # static CRT (/MT) and simply defines malloc & friends (plus
  # CRT-internal _malloc_base etc), so that CRT's own heap objects
  # never get pulled in from libucrt.lib.
  if(BUILD_SHARED_LIBS)
    message(FATAL_ERROR "GPERFTOOLS_WINDOWS_OVERRIDE requires -DBUILD_SHARED_LIBS=OFF")
  endif()
  set(TCMALLOC_CC src/windows/override_functions.cc)
  add_compile_definitions(WIN32_OVERRIDE_ALLOCATORS)
else()
  set(TCMALLOC_CC src/windows/patch_functions.cc)
endif()

# patch_function uses -lpsapi and spinlock bits use -synchronization
# and -lshlwapi
target_link_libraries(common PUBLIC psapi synchronization shlwapi)

endif()

if(BUILD_TESTING)
  add_library(gtest STATIC vendor/googletest/googletest/src/gtest_main.cc
    vendor/googletest/googletest/src/gtest-assertion-result.cc
    vendor/googletest/googletest/src/gtest-death-test.cc
    vendor/googletest/googletest/src/gtest-filepath.cc
    vendor/googletest/googletest/src/gtest-matchers.cc
    vendor/googletest/googletest/src/gtest-port.cc
    vendor/googletest/googletest/src/gtest-printers.cc
    vendor/googletest/googletest/src/gtest-test-part.cc
    vendor/googletest/googletest/src/gtest-typed-test.cc
    vendor/googletest/googletest/src/gtest.cc)
  target_include_directories(gtest PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/googletest/googletest>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/googletest/googletest/include>)

  target_include_directories(gtest INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/googletest/googletest/include>)

  add_executable(low_level_alloc_unittest
          src/tests/low_level_alloc_unittest.cc)
  target_compile_definitions(low_level_alloc_unittest PRIVATE NO_TCMALLOC_SAMPLES PERFTOOLS_DLL_DECL= )
  target_link_libraries(low_level_alloc_unittest low_level_alloc common gtest)
  add_test(low_level_alloc_unittest low_level_alloc_unittest)

  add_library(single_stepper STATIC src/base/single_stepper.cc)
  target_link_libraries(single_stepper PRIVATE common)
endif()

### ------- stack trace

if(WITH_STACK_TRACE)
  ### Making the library
  add_library(stacktrace STATIC
    src/stacktrace.cc
    src/base/elf_mem_image.cc
    src/base/vdso_support.cc)
  target_link_libraries(stacktrace PRIVATE ${unwind_libs})
  if(BUILD_SHARED_LIBS)
    set_property(TARGET stacktrace
                 PROPERTY POSITION_INDEPENDENT_CODE ON)
  endif()

  if(BUILD_WITH_AW_BACKTRACE)
    # aw-backtrace has .S files. Enable ASM only here, so other
    # configurations (e.g. Windows) don't need an assembler.
    enable_language(ASM)
    # note, deliberately not inheriting the project's global include dirs
    # and defines beyond what aw-backtrace itself needs.
    add_library(aw_backtrace STATIC
      vendor/aw-backtrace/aw-asm-aarch64.S
      vendor/aw-backtrace/aw-asm-x86_64.S
      vendor/aw-backtrace/aw-backtrace.cc
      vendor/aw-backtrace/backtrace-core.cc
      vendor/aw-backtrace/aw-addrcheck.c
      src/stacktrace-aw-backtrace.cc)
    set_target_properties(aw_backtrace PROPERTIES
      CXX_STANDARD 20
      CXX_STANDARD_REQUIRED ON
      CXX_EXTENSIONS ON)
    target_include_directories(aw_backtrace PRIVATE
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/aw-backtrace/include>)
    target_compile_definitions(aw_backtrace PRIVATE AW_RENAME_PREFIX=tcmalloc_)
    # Hidden visibility keeps each of our .so-s (e.g. libtcmalloc and
    # libprofiler) with its own private copy of aw-backtrace. Otherwise
    # the copies interpose each other's symbols and state at runtime.
    target_compile_options(aw_backtrace PRIVATE
      -fno-exceptions
      -fvisibility=hidden
      -include ${CMAKE_CURRENT_SOURCE_DIR}/vendor/aw-backtrace/renamings.h)
    if(BUILD_SHARED_LIBS)
      set_property(TARGET aw_backtrace
                   PROPERTY POSITION_INDEPENDENT_CODE ON)
    endif()
    target_link_libraries(stacktrace PRIVATE aw_backtrace)
  endif()

  if(BUILD_TESTING)
    add_executable(stacktrace_unittest
      src/tests/stacktrace_unittest.cc
      src/stacktrace.cc
      src/base/elf_mem_image.cc
      src/base/vdso_support.cc)
    target_link_libraries(stacktrace_unittest ${unwind_libs} common gtest)
    if(BUILD_WITH_AW_BACKTRACE)
      target_link_libraries(stacktrace_unittest aw_backtrace)
    endif()
    target_compile_definitions(stacktrace_unittest PRIVATE STACKTRACE_IS_TESTED PERFTOOLS_DLL_DECL= )
    add_test(stacktrace_unittest stacktrace_unittest)

    add_executable(check_address_test src/tests/check_address_test.cc)
    target_link_libraries(check_address_test common gtest)
    add_test(check_address_test check_address_test)
  endif()

endif()

### ------- tcmalloc_minimal (thread-caching malloc)

### Making the library

set(MINIMAL_MALLOC_SRC
  src/common.cc
  src/internal_logging.cc
  ${SYSTEM_ALLOC_CC}
  src/memfs_malloc.cc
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

add_library(tcmalloc_minimal ${TCMALLOC_CC} ${MINIMAL_MALLOC_SRC})
if(GPERFTOOLS_ENABLE_BROKEN_INSTALL_TARGETS)
  install(TARGETS tcmalloc_minimal)
endif()
target_compile_definitions(tcmalloc_minimal PRIVATE NO_TCMALLOC_SAMPLES)
target_link_options(tcmalloc_minimal INTERFACE ${TCMALLOC_FLAGS})
target_link_libraries(tcmalloc_minimal PRIVATE common)

if(BUILD_TESTING)
  add_executable(tcmalloc_minimal_unittest
    src/tests/tcmalloc_unittest.cc
    src/tests/testutil.cc)
  target_link_libraries(tcmalloc_minimal_unittest tcmalloc_minimal gtest single_stepper)
  add_test(tcmalloc_minimal_unittest tcmalloc_minimal_unittest)

  add_executable(tcmalloc_minimal_large_unittest
          src/tests/tcmalloc_large_unittest.cc
          src/tests/testutil.cc)
  target_link_libraries(tcmalloc_minimal_large_unittest tcmalloc_minimal)
  add_test(tcmalloc_minimal_large_unittest tcmalloc_minimal_large_unittest)

  add_executable(tcmalloc_minimal_large_heap_fragmentation_unittest
          src/tests/large_heap_fragmentation_unittest.cc)
  target_link_libraries(
          tcmalloc_minimal_large_heap_fragmentation_unittest tcmalloc_minimal gtest)
  add_test(tcmalloc_minimal_large_heap_fragmentation_unittest tcmalloc_minimal_large_heap_fragmentation_unittest)

  add_executable(addressmap_unittest
          src/tests/addressmap_unittest.cc)
  target_link_libraries(addressmap_unittest common gtest)
  add_test(addressmap_unittest addressmap_unittest)

  add_executable(system_alloc_unittest src/tests/system-alloc_unittest.cc)
  target_link_libraries(system_alloc_unittest tcmalloc_minimal gtest)
  add_test(system_alloc_unittest system_alloc_unittest)

  if(NOT MINGW AND NOT MSVC)
    add_executable(unique_path_unittest src/tests/unique_path_unittest.cc)
    target_link_libraries(unique_path_unittest common gtest)
    add_test(unique_path_unittest unique_path_unittest)
  endif()

  add_executable(packed_cache_test src/tests/packed-cache_test.cc src/internal_logging.cc)
  target_compile_definitions(packed_cache_test PRIVATE PERFTOOLS_DLL_DECL= )
  target_link_libraries(packed_cache_test common gtest)
  add_test(packed_cache_test packed_cache_test)

  add_executable(frag_unittest src/tests/frag_unittest.cc)
  target_link_libraries(frag_unittest tcmalloc_minimal gtest)
  add_test(frag_unittest frag_unittest)

  add_executable(markidle_unittest
          src/tests/markidle_unittest.cc
          src/tests/testutil.cc)
  target_link_libraries(markidle_unittest tcmalloc_minimal gtest)
  add_test(markidle_unittest markidle_unittest)

  add_executable(current_allocated_bytes_test
          src/tests/current_allocated_bytes_test.cc)
  target_link_libraries(current_allocated_bytes_test tcmalloc_minimal gtest)
  add_test(current_allocated_bytes_test current_allocated_bytes_test)

  add_executable(malloc_hook_test
          src/tests/malloc_hook_test.cc
          src/malloc_hook.cc
          src/tests/testutil.cc)
  target_compile_definitions(malloc_hook_test PRIVATE NO_TCMALLOC_SAMPLES PERFTOOLS_DLL_DECL= )
  target_link_libraries(malloc_hook_test common gtest)
  add_test(malloc_hook_test malloc_hook_test)

  add_executable(malloc_extension_test src/tests/malloc_extension_test.cc)
  target_link_libraries(malloc_extension_test tcmalloc_minimal gtest)
  add_test(malloc_extension_test malloc_extension_test)

  add_executable(malloc_extension_c_test src/tests/malloc_extension_c_test.cc)
  target_link_libraries(malloc_extension_c_test tcmalloc_minimal gtest)
  add_test(malloc_extension_c_test malloc_extension_c_test)

  if(NOT MINGW AND NOT MSVC)
    add_executable(fork_stress_unittest src/tests/fork_stress_unittest.cc)
    target_link_libraries(fork_stress_unittest tcmalloc_minimal gtest)
    add_test(fork_stress_unittest fork_stress_unittest)
  endif()

  if(NOT MINGW AND NOT MSVC AND NOT APPLE)
    add_executable(memalign_unittest src/tests/memalign_unittest.cc src/tests/testutil.cc)
    target_link_libraries(memalign_unittest tcmalloc_minimal gtest)
    add_test(memalign_unittest memalign_unittest)
  endif()

  # page heap test is somewhat special it compiles and links entirety
  # of tcmalloc statically. We'll eventually make it right.
  add_executable(page_heap_test src/tests/page_heap_test.cc ${TCMALLOC_CC} ${MINIMAL_MALLOC_SRC})
  target_compile_definitions(page_heap_test PRIVATE NO_TCMALLOC_SAMPLES PERFTOOLS_DLL_DECL= )
  target_link_libraries(page_heap_test common gtest)
  add_test(page_heap_test page_heap_test)

  add_executable(pagemap_unittest src/tests/pagemap_unittest.cc src/internal_logging.cc)
  target_compile_definitions(pagemap_unittest PRIVATE PERFTOOLS_DLL_DECL= )
  target_link_libraries(pagemap_unittest common gtest)
  add_test(pagemap_unittest pagemap_unittest)

  add_executable(safe_strerror_test src/tests/safe_strerror_test.cc src/safe_strerror.cc)
  target_link_libraries(safe_strerror_test common gtest)
  add_test(safe_strerror_test safe_strerror_test)

  add_executable(cleanup_test src/tests/cleanup_test.cc)
  target_link_libraries(cleanup_test gtest)
  add_test(cleanup_test cleanup_test)

  add_executable(function_ref_test src/tests/function_ref_test.cc)
  target_link_libraries(function_ref_test gtest)
  add_test(function_ref_test function_ref_test)

  add_executable(generic_writer_test src/tests/generic_writer_test.cc)
  target_link_libraries(generic_writer_test common gtest)
  add_test(generic_writer_test generic_writer_test)

  add_executable(proc_maps_iterator_test src/tests/proc_maps_iterator_test.cc)
  target_link_libraries(proc_maps_iterator_test common gtest)
  add_test(proc_maps_iterator_test proc_maps_iterator_test)

  add_executable(for_each_line_test src/tests/for_each_line_test.cc)
  target_link_libraries(for_each_line_test common gtest)
  add_test(for_each_line_test for_each_line_test)

  add_executable(realloc_unittest src/tests/realloc_unittest.cc)
  target_link_libraries(realloc_unittest tcmalloc_minimal gtest)
  add_test(realloc_unittest realloc_unittest)

  add_executable(stack_trace_table_test
    src/tests/stack_trace_table_test.cc
    src/stack_trace_table.cc
    src/internal_logging.cc)
  target_compile_definitions(stack_trace_table_test PRIVATE STACK_TRACE_TABLE_IS_TESTED PERFTOOLS_DLL_DECL= )
  target_link_libraries(stack_trace_table_test common gtest)
  add_test(stack_trace_table_test stack_trace_table_test)

  add_executable(thread_dealloc_unittest
          src/tests/thread_dealloc_unittest.cc
          src/tests/testutil.cc)
  target_link_libraries(thread_dealloc_unittest tcmalloc_minimal)
  add_test(thread_dealloc_unittest thread_dealloc_unittest)

  add_executable(min_per_thread_cache_size_test src/tests/min_per_thread_cache_size_test.cc)
  target_link_libraries(min_per_thread_cache_size_test tcmalloc_minimal gtest)
  add_test(min_per_thread_cache_size_test min_per_thread_cache_size_test)

  # preamble_patcher_test needs shortproc.asm, which is amd64-only
  # MASM (ml64). PreamblePatcher itself lives in the `common` library.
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
    target_link_libraries(preamble_patcher_test common)
    add_test(preamble_patcher_test preamble_patcher_test)
  endif()
endif()

### ------- tcmalloc_minimal_debug (thread-caching malloc with debugallocation)

if(GPERFTOOLS_BUILD_DEBUGALLOC)
  add_library(libbacktrace
    STATIC
    vendor/libbacktrace-integration/file-format.c
    vendor/libbacktrace/dwarf.c
    vendor/libbacktrace/fileline.c
    vendor/libbacktrace/posix.c
    vendor/libbacktrace/sort.c
    vendor/libbacktrace/state.c
    vendor/libbacktrace/read.c)
  target_compile_options(libbacktrace PRIVATE
    -fvisibility=hidden)
  target_include_directories(libbacktrace BEFORE PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/libbacktrace-integration>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor/libbacktrace>)
  add_library(symbolize
    STATIC
    src/symbolize.cc
    vendor/libbacktrace-integration/backtrace-alloc.cc)
  target_link_libraries(symbolize PRIVATE libbacktrace)
  if(BUILD_SHARED_LIBS)
    set_property(TARGET libbacktrace PROPERTY POSITION_INDEPENDENT_CODE ON)
    set_property(TARGET symbolize PROPERTY POSITION_INDEPENDENT_CODE ON)
  endif()

  # Note, we use src/tcmalloc.cc and not ${TCMALLOC_CC}. Debug
  # allocation layer is not supported with windows patching.
  add_library(tcmalloc_minimal_debug src/debugallocation.cc src/tcmalloc.cc ${MINIMAL_MALLOC_SRC})
  if(GPERFTOOLS_ENABLE_BROKEN_INSTALL_TARGETS)
    install(TARGETS tcmalloc_minimal_debug)
  endif()
  target_compile_definitions(tcmalloc_minimal_debug PRIVATE NO_TCMALLOC_SAMPLES TCMALLOC_WITH_DEBUGALLOC)
  target_link_libraries(tcmalloc_minimal_debug PRIVATE symbolize low_level_alloc common)

  ### Unittests

  if(BUILD_TESTING)
    add_executable(tcmalloc_minimal_debug_unittest src/tests/tcmalloc_unittest.cc src/tests/testutil.cc)
    target_link_libraries(tcmalloc_minimal_debug_unittest tcmalloc_minimal_debug gtest single_stepper)
    add_test(tcmalloc_minimal_debug_unittest tcmalloc_minimal_debug_unittest)

    add_executable(malloc_extension_debug_test src/tests/malloc_extension_test.cc)
    target_link_libraries(malloc_extension_debug_test tcmalloc_minimal_debug gtest)
    add_test(malloc_extension_debug_test malloc_extension_debug_test)

    if(NOT MINGW AND NOT APPLE)
      add_executable(memalign_debug_unittest src/tests/memalign_unittest.cc src/tests/testutil.cc)
      target_link_libraries(memalign_debug_unittest
              tcmalloc_minimal_debug gtest)
      add_test(memalign_debug_unittest memalign_debug_unittest)
    endif()

    add_executable(realloc_debug_unittest src/tests/realloc_unittest.cc)
    target_link_libraries(realloc_debug_unittest PUBLIC tcmalloc_minimal_debug gtest)
    add_test(realloc_debug_unittest realloc_debug_unittest)

    if(WITH_STACK_TRACE)
      add_executable(debugallocation_test src/tests/debugallocation_test.cc)
      target_link_libraries(debugallocation_test tcmalloc_debug gtest)
      add_test(debugallocation_test debugallocation_test)
    endif()
  endif()
endif()

if(GPERFTOOLS_BUILD_BENCHMARK)
  add_library(run_benchmark STATIC benchmark/run_benchmark.cc)

  add_executable(malloc_bench benchmark/malloc_bench.cc)
  target_link_libraries(malloc_bench tcmalloc_minimal run_benchmark)

  if(GPERFTOOLS_BUILD_HEAP_PROFILER)
    add_executable(malloc_bench_shared_full benchmark/malloc_bench.cc)
    target_link_libraries(malloc_bench_shared_full run_benchmark tcmalloc)
  endif()

  add_executable(binary_trees benchmark/binary_trees.cc)
  target_link_libraries(binary_trees tcmalloc_minimal)
  add_executable(binary_trees_shared benchmark/binary_trees.cc)
  target_link_libraries(binary_trees_shared tcmalloc_minimal)
endif()

### ------- tcmalloc (thread-caching malloc + heap profiler)

if(GPERFTOOLS_BUILD_HEAP_PROFILER)
  if(GPERFTOOLS_EMERGENCY_MALLOC)
    set(EMERGENCY_MALLOC_CC src/emergency_malloc.cc)
    set(EMERGENCY_MALLOC_DEFINE ENABLE_EMERGENCY_MALLOC)
  else()
    set(EMERGENCY_MALLOC_CC )
  endif()

  ### Making the library

  set(FULL_MALLOC_SRC
    ${MINIMAL_MALLOC_SRC}
    src/heap-profile-table.cc
    src/heap-profiler.cc
    ${EMERGENCY_MALLOC_CC}
    src/malloc_backtrace.cc
    src/heap-checker-stub.cc)
  add_library(tcmalloc ${TCMALLOC_CC} ${FULL_MALLOC_SRC})
  if(GPERFTOOLS_ENABLE_BROKEN_INSTALL_TARGETS)
    install(TARGETS tcmalloc)
  endif()
  target_compile_definitions(tcmalloc PRIVATE ${EMERGENCY_MALLOC_DEFINE})
  target_link_libraries(tcmalloc PRIVATE stacktrace low_level_alloc common)
  target_link_options(tcmalloc INTERFACE ${TCMALLOC_FLAGS})

  ### Unittests
  if(BUILD_TESTING)
    add_executable(tcmalloc_unittest src/tests/tcmalloc_unittest.cc src/tests/testutil.cc)
    target_link_libraries(tcmalloc_unittest tcmalloc gtest single_stepper)
    add_test(tcmalloc_unittest tcmalloc_unittest)

    add_executable(tcmalloc_large_unittest src/tests/tcmalloc_large_unittest.cc)
    target_link_libraries(tcmalloc_large_unittest tcmalloc)
    add_test(tcmalloc_large_unittest tcmalloc_large_unittest)

    add_executable(tcmalloc_large_heap_fragmentation_unittest src/tests/large_heap_fragmentation_unittest.cc)
    target_link_libraries(tcmalloc_large_heap_fragmentation_unittest tcmalloc gtest)
    add_test(tcmalloc_large_heap_fragmentation_unittest tcmalloc_large_heap_fragmentation_unittest)

    add_executable(heap_checker_stub_test src/tests/heap-checker-stub-test.cc)
    target_link_libraries(heap_checker_stub_test tcmalloc)
    add_test(heap_checker_stub_test heap_checker_stub_test)

    add_executable(sampler_test src/tests/sampler_test.cc
      src/sampler.cc
      src/base/spinlock.cc
      src/base/spinlock_internal.cc
      src/base/sysinfo.cc
      src/base/getenv.cc
      src/base/logging.cc)
    target_link_libraries(sampler_test gtest)
    add_test(sampler_test sampler_test)

    add_executable(posix_testutil_test src/tests/posix_testutil_test.cc src/tests/posix_testutil.cc)
    target_link_libraries(posix_testutil_test gtest)
    add_test(posix_testutil_test posix_testutil_test)

    # These unittests often need to run binaries.  They're in the current dir
    list(APPEND TESTS_ENVIRONMENT BINDIR=.)
    set(sampling_test_SOURCES src/tests/sampling_test.cc src/tests/posix_testutil.cc)
    add_executable(sampling_test ${sampling_test_SOURCES})
    target_link_libraries(sampling_test tcmalloc)
    add_test(sampling_test sampling_test)

    if(GPERFTOOLS_BUILD_HEAP_PROFILER)
      add_executable(heap-profiler_unittest src/tests/heap-profiler_unittest.cc src/tests/posix_testutil.cc)
      target_link_libraries(heap-profiler_unittest tcmalloc gtest)
      add_test(heap-profiler_unittest heap-profiler_unittest)
    endif()
  endif()

endif()

### ------- tcmalloc with debugallocation
if(GPERFTOOLS_BUILD_DEBUGALLOC)
  if(GPERFTOOLS_BUILD_HEAP_PROFILER)
    add_library(tcmalloc_debug src/debugallocation.cc src/tcmalloc.cc ${FULL_MALLOC_SRC})
    if(GPERFTOOLS_ENABLE_BROKEN_INSTALL_TARGETS)
      install(TARGETS tcmalloc_debug)
    endif()
    target_compile_definitions(tcmalloc_debug PRIVATE ${EMERGENCY_MALLOC_DEFINE} TCMALLOC_WITH_DEBUGALLOC)
    target_link_libraries(tcmalloc_debug PRIVATE symbolize low_level_alloc stacktrace common)

    ### Unittests
    if(BUILD_TESTING)
      add_executable(tcmalloc_debug_unittest src/tests/tcmalloc_unittest.cc src/tests/testutil.cc)
      target_link_libraries(tcmalloc_debug_unittest tcmalloc_debug gtest single_stepper)
      add_test(tcmalloc_debug_unittest tcmalloc_debug_unittest)

      add_executable(sampling_debug_test ${sampling_test_SOURCES})
      target_link_libraries(sampling_debug_test tcmalloc_debug)
      add_test(sampling_debug_test sampling_debug_test)

      if(GPERFTOOLS_BUILD_HEAP_PROFILER)
        add_executable(heap-profiler_debug_unittest src/tests/heap-profiler_unittest.cc src/tests/posix_testutil.cc)
        target_link_libraries(heap-profiler_debug_unittest tcmalloc_debug gtest)
        add_test(heap-profiler_debug_unittest heap-profiler_debug_unittest)
      endif()
    endif()
  endif()
endif()

### ------- CPU profiler
if(GPERFTOOLS_BUILD_CPU_PROFILER)

  add_library(profiler
      src/profiler.cc
      src/profile-handler.cc
      src/profiledata.cc)
  if(GPERFTOOLS_ENABLE_BROKEN_INSTALL_TARGETS)
    install(TARGETS profiler)
  endif()
  target_link_libraries(profiler PRIVATE stacktrace common)

  if(BUILD_TESTING)
    add_executable(getpc_test src/tests/getpc_test.cc)
    add_test(getpc_test getpc_test)

    add_executable(profiledata_unittest
      src/tests/profiledata_unittest.cc src/profiledata.cc)
    target_link_libraries(profiledata_unittest stacktrace common gtest)
    add_test(profiledata_unittest profiledata_unittest)

    add_executable(profile_handler_unittest
      src/tests/profile-handler_unittest.cc src/profile-handler.cc)
    target_link_libraries(profile_handler_unittest stacktrace common gtest)
    add_test(profile_handler_unittest profile_handler_unittest)

    add_test(NAME profiler_unittest.sh
            COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/src/tests/profiler_unittest.sh")

    add_executable(profiler_unittest src/tests/profiler_unittest.cc
            src/tests/testutil.h src/tests/testutil.cc)
    target_link_libraries(profiler_unittest PRIVATE profiler)

    if(GPERFTOOLS_BUILD_HEAP_PROFILER)
      add_executable(tcmalloc_and_profiler_libs_test
        src/tests/tcmalloc_and_profiler_libs_test.cc)
      target_link_libraries(tcmalloc_and_profiler_libs_test tcmalloc profiler)
      add_test(tcmalloc_and_profiler_libs_test tcmalloc_and_profiler_libs_test)
    endif()
  endif()
endif()

if(BUILD_TESTING)
  get_directory_property(tests TESTS)
  if(TESTS_ENVIRONMENT)
    foreach(test IN LISTS tests)
      set_tests_properties(${test} PROPERTIES ENVIRONMENT "${TESTS_ENVIRONMENT}")
    endforeach()
  endif()
endif()

if(gperftools_is_top_level)
  message(WARNING "note: gperftools' cmake support is incomplete and is best-effort only")
endif()
