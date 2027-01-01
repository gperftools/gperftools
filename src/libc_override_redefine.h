// -*- Mode: C++; c-basic-offset: 2; indent-tabs-mode: nil -*-
// Copyright (c) 2011, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

// ---
// Author: Craig Silverstein <opensource@google.com>
//
// Used on systems that don't have their own definition of
// malloc/new/etc.  (Typically this will be a windows msvcrt.dll that
// has been edited to remove the definitions.)  We can just define our
// own as normal functions.
//
// This should also work on systems were all the malloc routines are
// defined as weak symbols, and there's no support for aliasing.

#ifndef TCMALLOC_LIBC_OVERRIDE_REDEFINE_H_
#define TCMALLOC_LIBC_OVERRIDE_REDEFINE_H_

#include <gperftools/tcmalloc.h>

// C++ runtime dll (msvcp140.dll) has its own operator new/delete, which we
// cannot replace. And some memory crosses the boundary. E.g. std::string
// returned by std::collate::transform may be allocated inside the dll, but
// it is freed by operator delete of the program. I.e. by ours, which then
// crashes. So everything, including C++ runtime, has to be linked
// statically.
//
// With bazel, pass --features=static_link_msvcrt
//
// With cmake, pass -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded (or
// MultiThreadedDebug), both when building gperftools and your program. If
// gperftools is embedded via add_subdirectory or FetchContent, set that
// variable before adding it.
//
// When invoking compiler directly, it is /MT (or /MTd).
//
// Note, same applies to other compilers (e.g. MinGW needs -static), but
// there we have no way to detect it.
#if defined(TCMALLOC_OVERRIDE_ONLY_CXX) && defined(_MSC_VER) && defined(_DLL)
#error Overriding only C++ operator new/delete needs static C++ runtime (/MT). See comment above for how to enable it.
#endif

void* operator new(size_t size) { return tc_new(size); }
void operator delete(void* p) CPP_NOTHROW { tc_delete(p); }
void* operator new[](size_t size) { return tc_newarray(size); }
void operator delete[](void* p) CPP_NOTHROW { tc_deletearray(p); }
void* operator new(size_t size, const std::nothrow_t& nt) CPP_NOTHROW { return tc_new_nothrow(size, nt); }
void* operator new[](size_t size, const std::nothrow_t& nt) CPP_NOTHROW { return tc_newarray_nothrow(size, nt); }
void operator delete(void* ptr, const std::nothrow_t& nt) CPP_NOTHROW { return tc_delete_nothrow(ptr, nt); }
void operator delete[](void* ptr, const std::nothrow_t& nt) CPP_NOTHROW { return tc_deletearray_nothrow(ptr, nt); }

void operator delete(void* p, size_t s) CPP_NOTHROW { tc_delete_sized(p, s); }
void operator delete[](void* p, size_t s) CPP_NOTHROW { tc_deletearray_sized(p, s); }

void* operator new(size_t size, std::align_val_t al) { return tc_new_aligned(size, al); }
void operator delete(void* p, std::align_val_t al) CPP_NOTHROW { tc_delete_aligned(p, al); }
void* operator new[](size_t size, std::align_val_t al) { return tc_newarray_aligned(size, al); }
void operator delete[](void* p, std::align_val_t al) CPP_NOTHROW { tc_deletearray_aligned(p, al); }
void* operator new(size_t size, std::align_val_t al, const std::nothrow_t& nt) CPP_NOTHROW {
  return tc_new_aligned_nothrow(size, al, nt);
}
void* operator new[](size_t size, std::align_val_t al, const std::nothrow_t& nt) CPP_NOTHROW {
  return tc_newarray_aligned_nothrow(size, al, nt);
}
void operator delete(void* ptr, std::align_val_t al, const std::nothrow_t& nt) CPP_NOTHROW {
  return tc_delete_aligned_nothrow(ptr, al, nt);
}
void operator delete[](void* ptr, std::align_val_t al, const std::nothrow_t& nt) CPP_NOTHROW {
  return tc_deletearray_aligned_nothrow(ptr, al, nt);
}

void operator delete(void* p, size_t s, std::align_val_t al) CPP_NOTHROW { tc_delete_sized_aligned(p, s, al); }
void operator delete[](void* p, size_t s, std::align_val_t al) CPP_NOTHROW { tc_deletearray_sized_aligned(p, s, al); }

#ifndef TCMALLOC_OVERRIDE_ONLY_CXX

extern "C" {
void* malloc(size_t s) { return tc_malloc(s); }
void free(void* p) { tc_free(p); }
void* realloc(void* p, size_t s) { return tc_realloc(p, s); }
void* calloc(size_t n, size_t s) { return tc_calloc(n, s); }
void cfree(void* p) { tc_cfree(p); }
void* memalign(size_t a, size_t s) { return tc_memalign(a, s); }
void* aligned_alloc(size_t a, size_t s) { return tc_memalign(a, s); }
void* valloc(size_t s) { return tc_valloc(s); }
void* pvalloc(size_t s) { return tc_pvalloc(s); }
int posix_memalign(void** r, size_t a, size_t s) { return tc_posix_memalign(r, a, s); }
void malloc_stats(void) { tc_malloc_stats(); }
int mallopt(int cmd, int v) { return tc_mallopt(cmd, v); }
#if GPERFTOOLS_HAS_MALLINFO
struct mallinfo mallinfo(void) { return tc_mallinfo(); }
#endif
#if GPERFTOOLS_HAS_MALLINFO2
struct mallinfo2 mallinfo2(void) { return tc_mallinfo2(); }
#endif
size_t malloc_size(void* p) { return tc_malloc_size(p); }
size_t malloc_usable_size(void* p) { return tc_malloc_size(p); }

// C23
void free_sized(void* p, size_t size) { return tc_free_sized(p, size); }
void free_aligned_sized(void* p, size_t align, size_t size) { return tc_free_aligned_sized(p, align, size); }
}  // extern "C"

#else  // TCMALLOC_OVERRIDE_ONLY_CXX

// Same as in windows/override_functions.cc: linking with
// /INCLUDE:__tcmalloc (-u__tcmalloc) forces this object (and thus our
// operator new/delete) into the link.
extern "C" {
PERFTOOLS_DLL_DECL void _tcmalloc();
void _tcmalloc() {}
PERFTOOLS_DLL_DECL void __tcmalloc();
void __tcmalloc() {}
}  // extern "C"

#endif  // TCMALLOC_OVERRIDE_ONLY_CXX

// No need to do anything at tcmalloc-registration time: we do it all
// via overriding weak symbols (at link time).
static void ReplaceSystemAlloc() {}

#endif  // TCMALLOC_LIBC_OVERRIDE_REDEFINE_H_
