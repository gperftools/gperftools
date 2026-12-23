# Package config for gperftools installed by the autotools build. Usage:
#
#   find_package(gperftools REQUIRED [COMPONENTS tcmalloc profiler])
#   target_link_libraries(foo PRIVATE gperftools::tcmalloc)
#
# Provides the same targets as our CMake build (gperftools::tcmalloc and
# gperftools::profiler), but via the .pc files that we also install.

include(CMakeFindDependencyMacro)
find_dependency(PkgConfig)

set(_gperftools_pc_dir "${CMAKE_CURRENT_LIST_DIR}/../../pkgconfig")
set(_gperftools_tcmalloc_pc "${_gperftools_pc_dir}/libtcmalloc.pc")
set(_gperftools_profiler_pc "${_gperftools_pc_dir}/libprofiler.pc")

# As in our CMake build, tcmalloc is the minimal one, if that is all
# that was built.
if(NOT EXISTS "${_gperftools_tcmalloc_pc}")
  set(_gperftools_tcmalloc_pc "${_gperftools_pc_dir}/libtcmalloc_minimal.pc")
endif()

foreach(comp IN ITEMS tcmalloc profiler)
  pkg_check_modules(GPERFTOOLS_${comp} QUIET IMPORTED_TARGET "${_gperftools_${comp}_pc}")
  if(GPERFTOOLS_${comp}_FOUND AND NOT TARGET gperftools::${comp})
    add_library(gperftools::${comp} INTERFACE IMPORTED)
    set_target_properties(gperftools::${comp} PROPERTIES
      INTERFACE_LINK_LIBRARIES PkgConfig::GPERFTOOLS_${comp})
  endif()
endforeach()

# tcmalloc is always there, so don't be silent if pkg-config fails
foreach(comp IN ITEMS tcmalloc ${gperftools_FIND_COMPONENTS})
  if(TARGET gperftools::${comp})
    set(gperftools_${comp}_FOUND TRUE)
  elseif(comp STREQUAL "tcmalloc" OR gperftools_FIND_REQUIRED_${comp})
    set(gperftools_FOUND FALSE)
    set(gperftools_NOT_FOUND_MESSAGE
      "${comp} (or something it requires) wasn't found by pkg-config in ${_gperftools_pc_dir}")
  endif()
endforeach()
