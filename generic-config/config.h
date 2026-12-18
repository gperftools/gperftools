/* -*- Mode: C++; c-basic-offset: 2; indent-tabs-mode: nil -*-
 * Copyright (c) 2024, gperftools Contributors
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 *     * Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above
 * copyright notice, this list of conditions and the following disclaimer
 * in the documentation and/or other materials provided with the
 * distribution.
 *     * Neither the name of Google Inc. nor the names of its
 * contributors may be used to endorse or promote products derived from
 * this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

// Compile-time equivalent of autotools's config.h, shared by CMake
// and Bazel builds. Detects platform headers and compiler features at
// compile time instead of running configure probes. Build-time
// options (USE_LIBUNWIND, BUILD_WITH_AW_BACKTRACE, HAVE_DECL_BACKTRACE,
// ENABLE_AGGRESSIVE_DECOMMIT_BY_DEFAULT, ENABLE_LARGE_ALLOC_REPORT,
// PREFER_LIBGCC_UNWINDER, TCMALLOC_ALIGN_8BYTES,
// TCMALLOC_PAGE_SIZE_SHIFT, TCMALLOC_DISABLE_SIZED_DELETE,
// PERFTOOLS_IS_A_DLL) are passed via -D by the build system as
// needed.
#ifndef GPERFTOOLS_CONFIG_H_
#define GPERFTOOLS_CONFIG_H_

// Include <features.h> first so __GLIBC__ is defined for checks below.
#if __has_include(<features.h>)
#define HAVE_FEATURES_H 1
#include <features.h>
#endif

// Sized delete operators trust passed size (define
// TCMALLOC_DISABLE_SIZED_DELETE to turn off).
#ifndef TCMALLOC_DISABLE_SIZED_DELETE
#define ENABLE_SIZED_DELETE 1
#endif

// Standard/platform headers.
#if __has_include(<asm/ptrace.h>)
#define HAVE_ASM_PTRACE_H 1
#endif
#if __has_include(<execinfo.h>)
#define HAVE_EXECINFO_H 1
#endif
#if __has_include(<fcntl.h>)
#define HAVE_FCNTL_H 1
#endif
#if __has_include(<glob.h>)
#define HAVE_GLOB_H 1
#endif
#if __has_include(<malloc.h>)
#define HAVE_MALLOC_H 1
#endif
#if __has_include(<sched.h>)
#define HAVE_SCHED_H 1
#endif
#if __has_include(<sys/cdefs.h>)
#define HAVE_SYS_CDEFS_H 1
#endif
#if __has_include(<sys/syscall.h>)
#define HAVE_SYS_SYSCALL_H 1
#endif
#if __has_include(<sys/types.h>)
#define HAVE_SYS_TYPES_H 1
#endif
#if __has_include(<sys/ucontext.h>)
#define HAVE_SYS_UCONTEXT_H 1
#endif
#if __has_include(<ucontext.h>)
#define HAVE_UCONTEXT_H 1
#endif
#if __has_include(<unistd.h>) && !defined(_WIN32)
#define HAVE_UNISTD_H 1
#endif

// Assume any non-Windows OS is modern enough for mmap and posix_memalign.
#ifndef _WIN32
#define HAVE_MMAP 1
#define HAVE_DECL_POSIX_MEMALIGN 1
#endif

// Legacy allocation APIs (memalign, valloc, pvalloc), sbrk, and
// program_invocation_name. On non-glibc systems (BSDs, macOS, musl,
// Android) some or all are omitted; leaving HAVE_DECL_* unset lets
// tcmalloc_internal.h provide matching extern "C" declarations, and
// mmap is used instead of sbrk.
#if defined(__GLIBC__)
#define HAVE_DECL_MEMALIGN 1
#define HAVE_DECL_VALLOC 1
#define HAVE_DECL_PVALLOC 1
#define HAVE_PROGRAM_INVOCATION_NAME 1
#define HAVE_SBRK 1
#endif

#ifdef __GNUC__
#define HAVE___ATTRIBUTE__ 1
#define HAVE___ATTRIBUTE__ALIGNED_FN 1

#if __has_include(<cxxabi.h>)
#define HAVE_CXA_DEMANGLE 1
#endif

// Both clang (even with -stdlib=libc++) and gcc have _Unwind_Backtrace,
// but we avoid it on OSX and FreeBSD because it recurses back into
// malloc (see matching comment in configure.ac).
#if !defined(__APPLE__) && !defined(__FreeBSD__) && !defined(_WIN32) && __has_include(<unwind.h>)
#define HAVE_UNWIND_BACKTRACE 1
#endif
#endif  // __GNUC__

// dllexport/dllimport on Windows DLL builds, visibility("default") on
// non-Windows (matching -fvisibility=hidden in CMake), empty otherwise.
#ifndef PERFTOOLS_DLL_DECL
#if defined(_WIN32) && defined(PERFTOOLS_IS_A_DLL)
#define PERFTOOLS_DLL_DECL __declspec(dllexport)
#define PERFTOOLS_DLL_DECL_FOR_UNITTESTS __declspec(dllimport)
#elif !defined(_WIN32) && defined(HAVE___ATTRIBUTE__)
#define PERFTOOLS_DLL_DECL __attribute__((visibility("default")))
#define PERFTOOLS_DLL_DECL_FOR_UNITTESTS __attribute__((visibility("default")))
#else
#define PERFTOOLS_DLL_DECL
#define PERFTOOLS_DLL_DECL_FOR_UNITTESTS
#endif
#endif

// C99 says: define this to get the PRI... macros from stdint.h
#ifndef __STDC_FORMAT_MACROS
#define __STDC_FORMAT_MACROS 1
#endif

#ifdef _WIN32
// TODO(csilvers): include windows/port.h in every relevant source file instead?
#include "windows/port.h"
#endif

#endif  // GPERFTOOLS_CONFIG_H_
