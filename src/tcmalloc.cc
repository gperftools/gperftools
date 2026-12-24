// -*- Mode: C++; c-basic-offset: 2; indent-tabs-mode: nil -*-
// Copyright (c) 2005, Google Inc.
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
// Author: Sanjay Ghemawat <opensource@google.com>
//
// A malloc that uses a per-thread cache to satisfy small malloc requests.
// (The time for malloc/free of a small object drops from 300 ns to 50 ns.)
//
// See docs/tcmalloc.html for a high-level
// description of how this malloc works.
//
// SYNCHRONIZATION
//  1. The thread-specific lists are accessed without acquiring any locks.
//     This is safe because each such list is only accessed by one thread.
//  2. We have a lock per central free-list, and hold it while manipulating
//     the central free list for a particular size.
//  3. The central page allocator is protected by "pageheap_lock".
//     The list of all thread caches and the thread cache size budget
//     (ThreadCache::thread_heaps_, max_size_ of every cache, etc) are
//     protected by a separate "threads_lock" (ThreadCache::threads_lock()).
//     Lock order is threads_lock -> pageheap_lock -> (metadata
//     allocation lock) -> (system allocator lock). Central free list
//     locks are never held while taking pageheap_lock or
//     threads_lock. See LockAllForFork in static_vars.cc.
//  4. The pagemap (which maps from page-number to descriptor),
//     can be read without holding any locks, and written while holding
//     the "pageheap_lock".
//  5. To improve performance, a subset of the information one can get
//     from the pagemap is cached in a data structure, pagemap_cache_,
//     that atomically reads and writes its entries.  This cache can be
//     read and written without locking.
//
//     This multi-threaded access to the pagemap is safe for fairly
//     subtle reasons.  We basically assume that when an object X is
//     allocated by thread A and deallocated by thread B, there must
//     have been appropriate synchronization in the handoff of object
//     X from thread A to thread B.  The same logic applies to pagemap_cache_.
//
// THE PAGEID-TO-SIZECLASS CACHE
// Hot PageID-to-sizeclass mappings are held by pagemap_cache_.  If this cache
// returns 0 for a particular PageID then that means "no information," not that
// the sizeclass is 0.  The cache may have stale information for pages that do
// not hold the beginning of any free()'able object.  Staleness is eliminated
// in Populate() for pages with sizeclass > 0 objects, and in do_malloc() and
// do_memalign() for all other relevant pages.
//
// PAGEMAP
// -------
// Page map contains a mapping from page id to Span.
//
// If Span s occupies pages [p..q],
//      pagemap[p] == s
//      pagemap[q] == s
//      pagemap[p+1..q-1] are undefined
//      pagemap[p-1] and pagemap[q+1] are defined:
//         nullptr if the corresponding page is not yet in the address space.
//         Otherwise it points to a Span.  This span may be free
//         or allocated.  If free, it is in one of pageheap's freelist.
//
// TODO: Bias reclamation to larger addresses
// TODO: Better testing
//
// 9/28/2003 (new page-level allocator replaces ptmalloc2):
// * malloc/free of small objects goes from ~300 ns to ~50 ns.
// * allocation of a reasonably complicated struct
//   goes from about 1100 ns to about 300 ns.

#include "config.h"
// At least for gcc on Linux/i386 and Linux/amd64 not adding throw()
// to tc_xxx functions actually ends up generating better code.
#define PERFTOOLS_NOTHROW
#include <gperftools/tcmalloc.h>

#include <errno.h>  // for ENOMEM, EINVAL, errno
#include <stdint.h>
#include <stddef.h>  // for size_t
#include <stdlib.h>
#include <string.h>  // for strcmp, memset, strlen, etc
#ifdef HAVE_UNISTD_H
#include <unistd.h>  // for getpagesize, write, etc
#endif
#include <algorithm>  // for max, min
#include <limits>     // for numeric_limits
#include <new>        // for nothrow_t (ptr only), etc
#include <vector>     // for vector

#include <gperftools/malloc_extension.h>
#include <gperftools/malloc_hook.h>  // for MallocHook
#include <gperftools/nallocx.h>
#include "base/basictypes.h"           // for int64
#include "base/commandlineflags.h"     // for RegisterFlagValidator, etc
#include "base/dynamic_annotations.h"  // for RunningOnValgrind
#include "base/getenv.h"
#include "base/spinlock.h"             // for SpinLockHolder
#include "central_freelist.h"
#include "common.h"               // for StackTrace, kPageShift, etc
#include "internal_logging.h"     // for ASSERT, TCMalloc_Printer, etc
#include "linked_list.h"          // for SLL_SetNext
#include "malloc_hook-inl.h"      // for tcmalloc::InvokeNewHook, etc
#include "page_heap.h"            // for PageHeap, PageHeap::Stats
#include "page_heap_allocator.h"  // for PageHeapAllocator
#include "span.h"                 // for Span, DLL_Prepend, etc
#include "stack_trace_table.h"    // for StackTraceTable
#include "static_vars.h"          // for Static
#include "system-alloc.h"         // for DumpSystemAllocatorStats, etc
#include "tcmalloc_guard.h"       // for TCMallocGuard
#include "tcmalloc_internal.h"    // for SetupMallocExtension, etc
#include "thread_cache.h"         // for ThreadCache
#include "thread_cache_ptr.h"

#include "malloc_backtrace.h"
#include "maybe_emergency_malloc.h"  // IWYU pragma: keep
#include "testing_portal.h"
#include "tcmalloc_impl.h"

#include "alloc_overlays.h"

#if defined(_WIN32) && !defined(WIN32_OVERRIDE_ALLOCATORS)
#define WIN32_DO_PATCHING 1
#endif

#include "libc_override.h"

using tcmalloc::kCrash;
using tcmalloc::Log;
using tcmalloc::PageHeap;
using tcmalloc::Span;
using tcmalloc::StackTrace;
using tcmalloc::Static;
using tcmalloc::ThreadCache;
using tcmalloc::ThreadCachePtr;
using tcmalloc::AllocOps;

using tcmalloc::TestingPortal;

DECLARE_double(tcmalloc_release_rate);
DECLARE_int64(tcmalloc_heap_limit_mb);

// Those common architectures are known to be safe w.r.t. aliasing function
// with "extra" unused args to function with fewer arguments (e.g.
// tc_delete_nothrow being aliased to tc_delete).
//
// Benefit of aliasing is relatively moderate. It reduces instruction
// cache pressure a bit (not relevant for largely unused
// tc_delete_nothrow, but is potentially relevant for
// tc_delete_aligned (or sized)). It also used to be the case that gcc
// 5+ optimization for merging identical functions kicked in and
// "screwed" one of the otherwise identical functions with extra
// jump. I am not able to reproduce that anymore.
#if !defined(__i386__) && !defined(__x86_64__) && !defined(__ppc__) && !defined(__PPC__) && !defined(__aarch64__) && \
    !defined(__mips__) && !defined(__arm__) && !defined(__loongarch64)
#undef TCMALLOC_NO_ALIASES
#define TCMALLOC_NO_ALIASES
#endif

#if defined(__GNUC__) && defined(__ELF__) && !defined(TCMALLOC_NO_ALIASES)
#define TC_ALIAS(name) __attribute__((alias(#name)))
#endif

extern "C" {
ATTRIBUTE_NOINLINE void* tc_malloc(size_t size) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_free(void* ptr) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_free_sized(void* ptr, size_t size) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_free_aligned_sized(void* ptr, size_t align, size_t size) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void* tc_realloc(void* ptr, size_t size) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void* tc_calloc(size_t nmemb, size_t size) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_cfree(void* ptr) PERFTOOLS_NOTHROW;

ATTRIBUTE_NOINLINE void* tc_memalign(size_t __alignment, size_t __size) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE int tc_posix_memalign(void** ptr, size_t align, size_t size) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void* tc_valloc(size_t __size) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void* tc_pvalloc(size_t __size) PERFTOOLS_NOTHROW;

ATTRIBUTE_NOINLINE void tc_malloc_stats(void) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE int tc_mallopt(int cmd, int value) PERFTOOLS_NOTHROW;
#if GPERFTOOLS_HAS_MALLINFO
ATTRIBUTE_NOINLINE struct mallinfo tc_mallinfo(void) PERFTOOLS_NOTHROW;
#endif
#ifdef GPERFTOOLS_HAS_MALLINFO2
ATTRIBUTE_NOINLINE struct mallinfo2 tc_mallinfo2(void) PERFTOOLS_NOTHROW;
#endif

ATTRIBUTE_NOINLINE void* tc_new(size_t size);
ATTRIBUTE_NOINLINE void tc_delete(void* p) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_delete_sized(void* p, size_t size) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void* tc_newarray(size_t size);
ATTRIBUTE_NOINLINE void tc_deletearray(void* p) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_deletearray_sized(void* p, size_t size) PERFTOOLS_NOTHROW;

// And the nothrow variants of these:
ATTRIBUTE_NOINLINE void* tc_new_nothrow(size_t size, const std::nothrow_t&) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void* tc_newarray_nothrow(size_t size, const std::nothrow_t&) PERFTOOLS_NOTHROW;
// Surprisingly, standard C++ library implementations use a
// nothrow-delete internally.  See, eg:
// http://www.dinkumware.com/manuals/?manual=compleat&page=new.html
ATTRIBUTE_NOINLINE void tc_delete_nothrow(void* ptr, const std::nothrow_t&) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_deletearray_nothrow(void* ptr, const std::nothrow_t&) PERFTOOLS_NOTHROW;

ATTRIBUTE_NOINLINE void* tc_new_aligned(size_t size, std::align_val_t al);
ATTRIBUTE_NOINLINE void tc_delete_aligned(void* p, std::align_val_t al) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_delete_sized_aligned(void* p, size_t size, std::align_val_t al) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void* tc_newarray_aligned(size_t size, std::align_val_t al);
ATTRIBUTE_NOINLINE void tc_deletearray_aligned(void* p, std::align_val_t al) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_deletearray_sized_aligned(void* p, size_t size, std::align_val_t al) PERFTOOLS_NOTHROW;

// And the nothrow variants of these:
ATTRIBUTE_NOINLINE void* tc_new_aligned_nothrow(size_t size, std::align_val_t al,
                                                const std::nothrow_t&) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void* tc_newarray_aligned_nothrow(size_t size, std::align_val_t al,
                                                     const std::nothrow_t&) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_delete_aligned_nothrow(void* ptr, std::align_val_t al,
                                                  const std::nothrow_t&) PERFTOOLS_NOTHROW;
ATTRIBUTE_NOINLINE void tc_deletearray_aligned_nothrow(void* ptr, std::align_val_t al,
                                                       const std::nothrow_t&) PERFTOOLS_NOTHROW;

// Some non-standard extensions that we support.

// This is equivalent to
//    OS X: malloc_size()
//    glibc: malloc_usable_size()
//    Windows: _msize()
ATTRIBUTE_NOINLINE size_t tc_malloc_size(void* p) PERFTOOLS_NOTHROW;
}  // extern "C"

// ----------------------- IMPLEMENTATION -------------------------------

namespace tcmalloc {
void* BaseMalloc(size_t size, size_t align, uint32_t flags);
void BaseFree(void* ptr, size_t size_hint, size_t align, uint32_t flags);
void* BaseReallocKeepOld(void* ptr, size_t new_size);
size_t BaseNAllocX(size_t size, size_t align);
size_t BaseUsableSize(const void* ptr);
bool BaseOwns(const void* ptr);

void* InitialMalloc(size_t size, size_t align, uint32_t flags);
void InitialFree(void* ptr, size_t size_hint, size_t align, uint32_t flags);
void* InitialReallocKeepOld(void* ptr, size_t new_size);
size_t InitialNAllocX(size_t size, size_t align);
size_t InitialUsableSize(const void* ptr);
bool InitialOwns(const void* ptr);

void* HooksOverlayMalloc(size_t size, size_t align, uint32_t flags);
void HooksOverlayFree(void* ptr, size_t size_hint, size_t align, uint32_t flags);
void* HooksOverlayReallocKeepOld(void* ptr, size_t new_size);
size_t HooksOverlayNAllocX(size_t size, size_t align);
size_t HooksOverlayUsableSize(const void* ptr);
bool HooksOverlayOwns(const void* ptr);

const AllocOps base_ops = {BaseMalloc, BaseFree, BaseReallocKeepOld, BaseNAllocX, BaseUsableSize, BaseOwns};
const AllocOps initial_ops = {InitialMalloc, InitialFree, InitialReallocKeepOld, InitialNAllocX, InitialUsableSize, InitialOwns};
const AllocOps hooks_overlay = {HooksOverlayMalloc, HooksOverlayFree, HooksOverlayReallocKeepOld, HooksOverlayNAllocX, HooksOverlayUsableSize, HooksOverlayOwns};

const AllocOps* active_overlay = &initial_ops;
const AllocOps* top_ops = &base_ops;

const AllocOps* InstallOverlay(const AllocOps* ops) {
#ifdef WIN32_DO_PATCHING
  // Patched windows CRT functions handle foreign pointers by
  // assuming that any pointer not owned by base tcmalloc is foreign
  // (see FreeFastPathPatched). Overlays may violate that.
  Log(kCrash, __FILE__, __LINE__, "overlays are not supported with windows patching");
#endif
  // Note, we're called during very first malloc (from InitModule),
  // so there are no other threads to worry about. Thus no locking or
  // memory ordering concerns.
  const AllocOps* prev = top_ops;
  top_ops = ops;
  UpdateActiveOverlayLocked();
  return prev;
}

void UpdateActiveOverlayLocked() {
  bool empty = (base::internal::new_hooks_.empty() && base::internal::delete_hooks_.empty());
  if (empty) {
    active_overlay = (top_ops == &base_ops) ? nullptr : top_ops;
  } else {
    active_overlay = &hooks_overlay;
  }
}

}  // namespace tcmalloc

static int tc_new_mode = 0;  // See tc_set_new_mode().

// Routines such as free() and realloc() catch some erroneous pointers
// passed to them, and invoke the below when they do.  (An erroneous pointer
// won't be caught if it's within a valid span or a stale span for which
// the pagemap cache has a non-zero sizeclass.) This is a cheap (source-editing
// required) kind of exception handling for these routines.
namespace {
ATTRIBUTE_NOINLINE void InvalidFree(void* ptr) {
  if (tcmalloc::IsEmergencyPtr(ptr)) {
    tcmalloc::EmergencyFree(ptr);
    return;
  }
  Log(kCrash, __FILE__, __LINE__, "Attempt to free invalid pointer", ptr);
}

size_t InvalidGetAllocatedSize(const void* ptr) {
  if (tcmalloc::IsEmergencyPtr(ptr)) {
    return tcmalloc::EmergencyAllocatedSize(ptr);
  }
  Log(kCrash, __FILE__, __LINE__, "Attempt to get the size of an invalid pointer", ptr);
  return 0;
}

}  // unnamed namespace

// Extract interesting stats
struct TCMallocStats {
  uint64_t thread_bytes;     // Bytes in thread caches
  uint64_t central_bytes;    // Bytes in central cache
  uint64_t transfer_bytes;   // Bytes in central transfer cache
  uint64_t metadata_bytes;   // Bytes alloced for metadata
  PageHeap::Stats pageheap;  // Stats from page heap
};

// Get stats into "r".  Also, if class_count != nullptr, class_count[k]
// will be set to the total number of objects of size class k in the
// central cache, transfer cache, and per-thread caches. If small_spans
// is non-nullptr, it is filled.  Same for large_spans.
static void ExtractStats(TCMallocStats* r, uint64_t* class_count, PageHeap::SmallSpanStats* small_spans,
                         PageHeap::LargeSpanStats* large_spans) {
  r->central_bytes = 0;
  r->transfer_bytes = 0;
  for (int cl = 0; cl < Static::num_size_classes(); ++cl) {
    const int length = Static::central_cache()[cl].length();
    const int tc_length = Static::central_cache()[cl].tc_length();
    const size_t cache_overhead = Static::central_cache()[cl].OverheadBytes();
    const size_t size = static_cast<uint64_t>(Static::sizemap()->ByteSizeForClass(cl));
    r->central_bytes += (size * length) + cache_overhead;
    r->transfer_bytes += (size * tc_length);
    if (class_count) {
      // Sum the lengths of all per-class freelists, except the per-thread
      // freelists, which get counted when we call GetThreadStats(), below.
      class_count[cl] = length + tc_length;
    }
  }

  // Add stats from per-thread heaps
  r->thread_bytes = 0;
  {
    SpinLockHolder h(ThreadCache::threads_lock());
    ThreadCache::GetThreadStats(&r->thread_bytes, class_count);
  }

  // Note, not nested with threads_lock section above. Stats are
  // inherently racy anyways.
  {
    SpinLockHolder h(Static::pageheap_lock());
    r->metadata_bytes = tcmalloc::metadata_system_bytes();
    r->pageheap = Static::pageheap()->StatsLocked();
    if (small_spans != nullptr) {
      Static::pageheap()->GetSmallSpanStatsLocked(small_spans);
    }
    if (large_spans != nullptr) {
      Static::pageheap()->GetLargeSpanStatsLocked(large_spans);
    }
  }
}

static double PagesToMiB(uint64_t pages) { return (pages << kPageShift) / 1048576.0; }

// WRITE stats to "out"
static void DumpStats(TCMalloc_Printer* out, int level) {
  TCMallocStats stats;
  uint64_t class_count[kClassSizesMax];
  PageHeap::SmallSpanStats small;
  PageHeap::LargeSpanStats large;
  if (level >= 2) {
    ExtractStats(&stats, class_count, &small, &large);
  } else {
    ExtractStats(&stats, nullptr, nullptr, nullptr);
  }

  static const double MiB = 1048576.0;

  const uint64_t virtual_memory_used = (stats.pageheap.system_bytes + stats.metadata_bytes);
  const uint64_t physical_memory_used = (virtual_memory_used - stats.pageheap.unmapped_bytes);
  const uint64_t bytes_in_use_by_app = (physical_memory_used - stats.metadata_bytes - stats.pageheap.free_bytes -
                                        stats.central_bytes - stats.transfer_bytes - stats.thread_bytes);

#ifdef TCMALLOC_SMALL_BUT_SLOW
  out->printf("NOTE:  SMALL MEMORY MODEL IS IN USE, PERFORMANCE MAY SUFFER.\n");
#endif
  out->printf(
      "------------------------------------------------\n"
      "MALLOC:   %12" PRIu64
      " (%7.1f MiB) Bytes in use by application\n"
      "MALLOC: + %12" PRIu64
      " (%7.1f MiB) Bytes in page heap freelist\n"
      "MALLOC: + %12" PRIu64
      " (%7.1f MiB) Bytes in central cache freelist\n"
      "MALLOC: + %12" PRIu64
      " (%7.1f MiB) Bytes in transfer cache freelist\n"
      "MALLOC: + %12" PRIu64
      " (%7.1f MiB) Bytes in thread cache freelists\n"
      "MALLOC: + %12" PRIu64
      " (%7.1f MiB) Bytes in malloc metadata\n"
      "MALLOC:   ------------\n"
      "MALLOC: = %12" PRIu64
      " (%7.1f MiB) Actual memory used (physical + swap)\n"
      "MALLOC: + %12" PRIu64
      " (%7.1f MiB) Bytes released to OS (aka unmapped)\n"
      "MALLOC:   ------------\n"
      "MALLOC: = %12" PRIu64
      " (%7.1f MiB) Virtual address space used\n"
      "MALLOC:\n"
      "MALLOC:   %12" PRIu64
      "              Spans in use\n"
      "MALLOC:   %12" PRIu64
      "              Thread heaps in use\n"
      "MALLOC:   %12" PRIu64
      "              Tcmalloc page size\n"
      "------------------------------------------------\n"
      "Call ReleaseFreeMemory() to release freelist memory to the OS"
      " (via madvise()).\n"
      "Bytes released to the OS take up virtual address space"
      " but no physical memory.\n",
      bytes_in_use_by_app, bytes_in_use_by_app / MiB, stats.pageheap.free_bytes, stats.pageheap.free_bytes / MiB,
      stats.central_bytes, stats.central_bytes / MiB, stats.transfer_bytes, stats.transfer_bytes / MiB,
      stats.thread_bytes, stats.thread_bytes / MiB, stats.metadata_bytes, stats.metadata_bytes / MiB,
      physical_memory_used, physical_memory_used / MiB, stats.pageheap.unmapped_bytes,
      stats.pageheap.unmapped_bytes / MiB, virtual_memory_used, virtual_memory_used / MiB,
      uint64_t(Static::span_allocator()->inuse()), uint64_t(ThreadCache::HeapsInUse()), uint64_t(kPageSize));

  if (level >= 2) {
    out->printf("------------------------------------------------\n");
    out->printf("Total size of freelists for per-thread caches,\n");
    out->printf("transfer cache, and central cache, by size class\n");
    out->printf("------------------------------------------------\n");
    uint64_t cumulative_bytes = 0;
    uint64_t cumulative_overhead = 0;
    for (uint32_t cl = 0; cl < Static::num_size_classes(); ++cl) {
      if (class_count[cl] > 0) {
        size_t cl_size = Static::sizemap()->ByteSizeForClass(cl);
        const uint64_t class_bytes = class_count[cl] * cl_size;
        cumulative_bytes += class_bytes;
        const uint64_t class_overhead = Static::central_cache()[cl].OverheadBytes();
        cumulative_overhead += class_overhead;
        out->printf(
            "class %3d [ %8zu bytes ] : "
            "%8" PRIu64
            " objs; %5.1f MiB; %5.1f cum MiB; "
            "%8.3f overhead MiB; %8.3f cum overhead MiB\n",
            cl, cl_size, class_count[cl], class_bytes / MiB, cumulative_bytes / MiB, class_overhead / MiB,
            cumulative_overhead / MiB);
      }
    }

    // append page heap info
    int nonempty_sizes = 0;
    for (int s = 0; s < kMaxPages; s++) {
      if (small.normal_length[s] + small.returned_length[s] > 0) {
        nonempty_sizes++;
      }
    }
    out->printf("------------------------------------------------\n");
    out->printf("PageHeap: %d sizes; %6.1f MiB free; %6.1f MiB unmapped\n", nonempty_sizes,
                stats.pageheap.free_bytes / MiB, stats.pageheap.unmapped_bytes / MiB);
    out->printf("------------------------------------------------\n");
    uint64_t total_normal = 0;
    uint64_t total_returned = 0;
    for (int s = 1; s <= kMaxPages; s++) {
      const int n_length = small.normal_length[s - 1];
      const int r_length = small.returned_length[s - 1];
      if (n_length + r_length > 0) {
        uint64_t n_pages = s * n_length;
        uint64_t r_pages = s * r_length;
        total_normal += n_pages;
        total_returned += r_pages;
        out->printf(
            "%6u pages * %6u spans ~ %6.1f MiB; %6.1f MiB cum"
            "; unmapped: %6.1f MiB; %6.1f MiB cum\n",
            s, (n_length + r_length), PagesToMiB(n_pages + r_pages), PagesToMiB(total_normal + total_returned),
            PagesToMiB(r_pages), PagesToMiB(total_returned));
      }
    }

    total_normal += large.normal_pages;
    total_returned += large.returned_pages;
    out->printf(
        ">%-5u large * %6u spans ~ %6.1f MiB; %6.1f MiB cum"
        "; unmapped: %6.1f MiB; %6.1f MiB cum\n",
        static_cast<unsigned int>(kMaxPages), static_cast<unsigned int>(large.spans),
        PagesToMiB(large.normal_pages + large.returned_pages), PagesToMiB(total_normal + total_returned),
        PagesToMiB(large.returned_pages), PagesToMiB(total_returned));
  }
}

static void PrintStats(int level) {
  const int kBufferSize = 16 << 10;
  char* buffer = new char[kBufferSize];
  TCMalloc_Printer printer(buffer, kBufferSize);
  DumpStats(&printer, level);
  auto unused = write(STDERR_FILENO, buffer, strlen(buffer));
  (void)unused;
  delete[] buffer;
}

static void IterateOverRanges(void* arg, MallocExtension::RangeFunction func) {
  PageID page = 1;  // Some code may assume that page==0 is never used
  bool done = false;
  while (!done) {
    // Accumulate a small number of ranges in a local buffer
    static const int kNumRanges = 16;
    static base::MallocRange ranges[kNumRanges];
    int n = 0;
    {
      SpinLockHolder h(Static::pageheap_lock());
      while (n < kNumRanges) {
        if (!Static::pageheap()->GetNextRange(page, &ranges[n])) {
          done = true;
          break;
        } else {
          uintptr_t limit = ranges[n].address + ranges[n].length;
          page = (limit + kPageSize - 1) >> kPageShift;
          n++;
        }
      }
    }

    for (int i = 0; i < n; i++) {
      (*func)(arg, &ranges[i]);
    }
  }
}

namespace tcmalloc {

// The "core" of GetOwnership implementation for tcmalloc.
ALWAYS_INLINE bool IsOwnedByUs(const void* ptr) {
  const PageID p = reinterpret_cast<uintptr_t>(ptr) >> kPageShift;
  // The rest of tcmalloc assumes that all allocated pointers use at
  // most kAddressBits bits.  If ptr doesn't, then it definitely
  // wasn't allocated by tcmalloc.
  if (PREDICT_FALSE((p >> (kAddressBits - kPageShift)) > 0)) {
    return false;
  }
  if (PREDICT_FALSE(!Static::IsInited())) {
    // We haven't allocated anything yet. And size class cache gives
    // bogus results until it is initialized.
    return tcmalloc::IsEmergencyPtr(ptr);
  }
  uint32_t cl;
  if (PREDICT_TRUE(Static::pageheap()->TryGetSizeClass(p, &cl))) {
    return true;
  }
  const Span* span = Static::pageheap()->GetDescriptor(p);
  if (PREDICT_TRUE(span)) {
    return true;
  }
  return tcmalloc::IsEmergencyPtr(ptr);
}

TestingPortal::~TestingPortal() = default;

bool TestingPortalImpl::HaveSystemRelease() {
  static bool have = ([]() {
    size_t actual;
    auto ptr = TCMalloc_SystemAlloc(kPageSize, &actual, 0);
    return TCMalloc_SystemRelease(ptr, actual);
  })();
  return have;
}

bool TestingPortalImpl::IsDebuggingMalloc() {
  return false;
}

bool TestingPortalImpl::HaveBacktraces() {
#ifdef NO_TCMALLOC_SAMPLES
  return false;
#else
  return true;
#endif
}

bool TestingPortalImpl::IsOverlayed() {
  return (active_overlay != nullptr);
}

size_t TestingPortalImpl::GetMinSpanSize() {
  return Static::sizemap()->min_span_size_in_pages() * kPageSize;
}

size_t TestingPortalImpl::GetMinAlign() {
  return kMinAlign;
}

size_t TestingPortalImpl::GetMaxSize() {
  return kMaxSize;
}

int64_t& TestingPortalImpl::GetSampleParameter() {
  return FLAGS_tcmalloc_sample_parameter;
}

double& TestingPortalImpl::GetReleaseRate() {
  return FLAGS_tcmalloc_release_rate;
}

int32_t& TestingPortalImpl::GetMaxFreeQueueSize() {
  abort();
}

bool TestingPortalImpl::HasEmergencyMalloc() {
  return kUseEmergencyMalloc;
}

bool TestingPortalImpl::IsEmergencyPtr(void* ptr) {
  return tcmalloc::IsEmergencyPtr(ptr);
}

void TestingPortalImpl::WithEmergencyMallocEnabled(FunctionRef<void()> body) {
  auto body_adaptor = [body](bool stacktrace_allowed) {
    CHECK(stacktrace_allowed);
    body();
  };
  FunctionRef<void(bool)> ref{body_adaptor};
  ThreadCachePtr::WithStacktraceScope(ref.fn, ref.data);
}

uint32_t TestingPortalImpl::GetSizeClass(void* p) {
  PageID pageid = reinterpret_cast<uintptr_t>(p) >> kPageShift;
  Span* span = Static::pageheap()->GetDescriptor(pageid);
  return span->sizeclass;
}

void TestingPortalImpl::WithOverlay(const AllocOps* ops, const AllocOps** next, FunctionRef<void()> body) {
  *next = top_ops;
  top_ops = ops;
  UpdateActiveOverlay();
  body();
  top_ops = *next;
  UpdateActiveOverlay();
}

TestingPortalImpl* TestingPortalImpl::Get() {
  static TestingPortalImpl* ptr = ([]() {
    static StaticStorage<TestingPortalImpl> storage;
    return storage.Construct();
  }());
  return ptr;
}


}  // namespace tcmalloc

using tcmalloc::TestingPortalImpl;

void TCMallocImplementation::GetStats(char* buffer, int buffer_length) {
  ASSERT(buffer_length > 0);
  TCMalloc_Printer printer(buffer, buffer_length);

  // Print level one stats unless lots of space is available
  if (buffer_length < 10000) {
    DumpStats(&printer, 1);
  } else {
    DumpStats(&printer, 2);
  }
}

void TCMallocImplementation::GetHeapSample(MallocExtensionWriter* writer) {
  if (FLAGS_tcmalloc_sample_parameter == 0) {
    const char* const kWarningMsg =
        "%warn\n"
        "%warn This heap profile does not have any data in it, because\n"
        "%warn the application was run with heap sampling turned off.\n"
        "%warn To get useful data from GetHeapSample(), you must\n"
        "%warn set the environment variable TCMALLOC_SAMPLE_PARAMETER to\n"
        "%warn a positive sampling period, such as 524288.\n"
        "%warn\n";
    writer->append(kWarningMsg, strlen(kWarningMsg));
  }
  MallocExtension::GetHeapSample(writer);
}

void** TCMallocImplementation::ReadStackTraces(int* sample_period) {
  tcmalloc::StackTraceTable table;
  {
    SpinLockHolder h(Static::pageheap_lock());
    Span* sampled = Static::sampled_objects();
    for (Span* s = sampled->next; s != sampled; s = s->next) {
      table.AddTrace(*reinterpret_cast<StackTrace*>(s->objects));
    }
  }
  *sample_period = ThreadCachePtr::Grab()->GetSamplePeriod();
  return table.ReadStackTracesAndClear();  // grabs and releases pageheap_lock
}

void** TCMallocImplementation::ReadHeapGrowthStackTraces() {
  // Note: growth stacks are append only, and updated atomically. So
  // we can just read them without any locks. And use arbitrarily long
  // (since they're never cleared/deleted).
  const StackTrace* head = Static::growth_stacks();
  return ProduceStackTracesDump(
             +[](const void** current_head) {
               const StackTrace* current = static_cast<const StackTrace*>(*current_head);
               *current_head = current->stack[tcmalloc::kMaxStackDepth - 1];
               return current;
             },
             head)
      .release();
}

size_t TCMallocImplementation::GetThreadCacheSize() {
  ThreadCache* tc = ThreadCachePtr::GetIfPresent();
  if (!tc) return 0;
  return tc->Size();
}

void TCMallocImplementation::Ranges(void* arg, RangeFunction func) {
  IterateOverRanges(arg, func);
}

bool TCMallocImplementation::GetNumericProperty(const char* name, size_t* value) {
  ASSERT(name != nullptr);

  if (strcmp(name, "generic.current_allocated_bytes") == 0) {
    TCMallocStats stats;
    ExtractStats(&stats, nullptr, nullptr, nullptr);
    *value = stats.pageheap.system_bytes - stats.thread_bytes - stats.central_bytes - stats.transfer_bytes -
             stats.pageheap.free_bytes - stats.pageheap.unmapped_bytes;
    return true;
  }

  if (strcmp(name, "generic.heap_size") == 0) {
    TCMallocStats stats;
    ExtractStats(&stats, nullptr, nullptr, nullptr);
    *value = stats.pageheap.system_bytes;
    return true;
  }

  if (strcmp(name, "generic.total_physical_bytes") == 0) {
    TCMallocStats stats;
    ExtractStats(&stats, nullptr, nullptr, nullptr);
    *value = stats.pageheap.system_bytes + stats.metadata_bytes - stats.pageheap.unmapped_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.slack_bytes") == 0) {
    // Kept for backwards compatibility.  Now defined externally as:
    //    pageheap_free_bytes + pageheap_unmapped_bytes.
    SpinLockHolder l(Static::pageheap_lock());
    PageHeap::Stats stats = Static::pageheap()->StatsLocked();
    *value = stats.free_bytes + stats.unmapped_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.central_cache_free_bytes") == 0) {
    TCMallocStats stats;
    ExtractStats(&stats, nullptr, nullptr, nullptr);
    *value = stats.central_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.transfer_cache_free_bytes") == 0) {
    TCMallocStats stats;
    ExtractStats(&stats, nullptr, nullptr, nullptr);
    *value = stats.transfer_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.thread_cache_free_bytes") == 0) {
    TCMallocStats stats;
    ExtractStats(&stats, nullptr, nullptr, nullptr);
    *value = stats.thread_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.pageheap_free_bytes") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = Static::pageheap()->StatsLocked().free_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.pageheap_unmapped_bytes") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = Static::pageheap()->StatsLocked().unmapped_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.pageheap_committed_bytes") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = Static::pageheap()->StatsLocked().committed_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.pageheap_scavenge_count") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = Static::pageheap()->StatsLocked().scavenge_count;
    return true;
  }

  if (strcmp(name, "tcmalloc.pageheap_commit_count") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = Static::pageheap()->StatsLocked().commit_count;
    return true;
  }

  if (strcmp(name, "tcmalloc.pageheap_total_commit_bytes") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = Static::pageheap()->StatsLocked().total_commit_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.pageheap_decommit_count") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = Static::pageheap()->StatsLocked().decommit_count;
    return true;
  }

  if (strcmp(name, "tcmalloc.pageheap_total_decommit_bytes") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = Static::pageheap()->StatsLocked().total_decommit_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.pageheap_reserve_count") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = Static::pageheap()->StatsLocked().reserve_count;
    return true;
  }

  if (strcmp(name, "tcmalloc.pageheap_total_reserve_bytes") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = Static::pageheap()->StatsLocked().total_reserve_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.max_total_thread_cache_bytes") == 0) {
    SpinLockHolder l(ThreadCache::threads_lock());
    *value = ThreadCache::overall_thread_cache_size();
    return true;
  }

  if (strcmp(name, "tcmalloc.min_per_thread_cache_bytes") == 0) {
    *value = ThreadCache::min_per_thread_cache_size();
    return true;
  }

  if (strcmp(name, "tcmalloc.current_total_thread_cache_bytes") == 0) {
    TCMallocStats stats;
    ExtractStats(&stats, nullptr, nullptr, nullptr);
    *value = stats.thread_bytes;
    return true;
  }

  if (strcmp(name, "tcmalloc.aggressive_memory_decommit") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = size_t(Static::pageheap()->GetAggressiveDecommit());
    return true;
  }

  if (strcmp(name, "tcmalloc.heap_limit_mb") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    *value = FLAGS_tcmalloc_heap_limit_mb;
    return true;
  }

  if (strcmp(name, "tcmalloc.impl.thread_cache_count") == 0) {
    SpinLockHolder h(ThreadCache::threads_lock());
    *value = ThreadCache::thread_heap_count();
    return true;
  }

  if (strcmp(name, "tcmalloc.sample_parameter") == 0) {
    *value = FLAGS_tcmalloc_sample_parameter;
    return true;
  }

  if (TestingPortal** portal = TestingPortal::CheckGetPortal(name, value); portal) {
    *portal = TestingPortalImpl::Get();
    *value = 1;
    return true;
  }

  return false;
}

bool TCMallocImplementation::SetNumericProperty(const char* name, size_t value) {
  ASSERT(name != nullptr);

  if (strcmp(name, "tcmalloc.max_total_thread_cache_bytes") == 0) {
    SpinLockHolder l(ThreadCache::threads_lock());
    ThreadCache::set_overall_thread_cache_size(value);
    return true;
  }

  if (strcmp(name, "tcmalloc.min_per_thread_cache_bytes") == 0) {
    ThreadCache::set_min_per_thread_cache_size(value);
    return true;
  }

  if (strcmp(name, "tcmalloc.aggressive_memory_decommit") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    Static::pageheap()->SetAggressiveDecommit(value != 0);
    return true;
  }

  if (strcmp(name, "tcmalloc.heap_limit_mb") == 0) {
    SpinLockHolder l(Static::pageheap_lock());
    FLAGS_tcmalloc_heap_limit_mb = value;
    return true;
  }

  if (strcmp(name, "tcmalloc.sample_parameter") == 0) {
    FLAGS_tcmalloc_sample_parameter = value;
    // By clearing current thread's cache we force next allocations
    // to read freshly updated sample parameter. This is only going
    // to affect current thread, but this is better than nothing.
    MallocExtension::instance()->MarkThreadIdle();
    return true;
  }

  return false;
}

void TCMallocImplementation::MarkThreadTemporarilyIdle() {
  MarkThreadIdle();
}

void TCMallocImplementation::MarkThreadIdle() {
  ThreadCache* cache = ThreadCachePtr::ReleaseAndClear();
  if (cache) {
    // When our thread had cache, lets delete it
    ThreadCache::DeleteCache(cache);
  }
}

SysAllocator* TCMallocImplementation::GetSystemAllocator() {
  SpinLockHolder h(Static::pageheap_lock());
  return tcmalloc_sys_alloc;
}

void TCMallocImplementation::SetSystemAllocator(SysAllocator* alloc) {
  SpinLockHolder h(Static::pageheap_lock());
  tcmalloc_sys_alloc = alloc;
}

void TCMallocImplementation::ReleaseToSystem(size_t num_bytes) {
  SpinLockHolder h(Static::pageheap_lock());
  if (num_bytes <= extra_bytes_released_) {
    // We released too much on a prior call, so don't release any
    // more this time.
    extra_bytes_released_ = extra_bytes_released_ - num_bytes;
    return;
  }
  num_bytes = num_bytes - extra_bytes_released_;
  // num_bytes might be less than one page.  If we pass zero to
  // ReleaseAtLeastNPages, it won't do anything, so we release a whole
  // page now and let extra_bytes_released_ smooth it out over time.
  Length num_pages = std::max<Length>(num_bytes >> kPageShift, 1);
  size_t bytes_released = Static::pageheap()->ReleaseAtLeastNPages(num_pages) << kPageShift;
  if (bytes_released > num_bytes) {
    extra_bytes_released_ = bytes_released - num_bytes;
  } else {
    // The PageHeap wasn't able to release num_bytes.  Don't try to
    // compensate with a big release next time.  Specifically,
    // ReleaseFreeMemory() calls ReleaseToSystem(LONG_MAX).
    extra_bytes_released_ = 0;
  }
}

void TCMallocImplementation::SetMemoryReleaseRate(double rate) {
  FLAGS_tcmalloc_release_rate = rate;
}

double TCMallocImplementation::GetMemoryReleaseRate() {
  return FLAGS_tcmalloc_release_rate;
}

namespace tcmalloc {

ATTRIBUTE_NOINLINE bool dispatch_owns(const void* ptr, const AllocOps* overlay) {
  if (ptr == nullptr) {
    return false;
  }
  // Like everything else, emergency pointers are handled before
  // overlays.
  if (IsEmergencyPtr(ptr)) {
    return true;
  }
  return overlay->Owns(ptr);
}

}  // namespace tcmalloc

MallocExtension::Ownership TCMallocImplementation::GetOwnership(const void* ptr) {
  if (const AllocOps* overlay = tcmalloc::ActiveOverlay(); PREDICT_FALSE(overlay != nullptr)) {
    return tcmalloc::dispatch_owns(ptr, overlay) ? kOwned : kNotOwned;
  }
  return tcmalloc::IsOwnedByUs(ptr) ? kOwned : kNotOwned;
}

void TCMallocImplementation::GetFreeListSizes(std::vector<MallocExtension::FreeListInfo>* v) {
  static const char kCentralCacheType[] = "tcmalloc.central";
  static const char kTransferCacheType[] = "tcmalloc.transfer";
  static const char kThreadCacheType[] = "tcmalloc.thread";
  static const char kPageHeapType[] = "tcmalloc.page";
  static const char kPageHeapUnmappedType[] = "tcmalloc.page_unmapped";
  static const char kLargeSpanType[] = "tcmalloc.large";
  static const char kLargeUnmappedSpanType[] = "tcmalloc.large_unmapped";

  v->clear();

  // central class information
  int64_t prev_class_size = 0;
  for (int cl = 1; cl < Static::num_size_classes(); ++cl) {
    size_t class_size = Static::sizemap()->ByteSizeForClass(cl);
    MallocExtension::FreeListInfo i;
    i.min_object_size = prev_class_size + 1;
    i.max_object_size = class_size;
    i.total_bytes_free = Static::central_cache()[cl].length() * class_size;
    i.type = kCentralCacheType;
    v->push_back(i);

    // transfer cache
    i.total_bytes_free = Static::central_cache()[cl].tc_length() * class_size;
    i.type = kTransferCacheType;
    v->push_back(i);

    prev_class_size = Static::sizemap()->ByteSizeForClass(cl);
  }

  // Add stats from per-thread heaps
  uint64_t class_count[kClassSizesMax];
  memset(class_count, 0, sizeof(class_count));
  {
    SpinLockHolder h(ThreadCache::threads_lock());
    uint64_t thread_bytes = 0;
    ThreadCache::GetThreadStats(&thread_bytes, class_count);
  }

  prev_class_size = 0;
  for (int cl = 1; cl < Static::num_size_classes(); ++cl) {
    MallocExtension::FreeListInfo i;
    i.min_object_size = prev_class_size + 1;
    i.max_object_size = Static::sizemap()->ByteSizeForClass(cl);
    i.total_bytes_free = class_count[cl] * Static::sizemap()->ByteSizeForClass(cl);
    i.type = kThreadCacheType;
    v->push_back(i);

    prev_class_size = Static::sizemap()->ByteSizeForClass(cl);
  }

  // append page heap info
  PageHeap::SmallSpanStats small;
  PageHeap::LargeSpanStats large;
  {
    SpinLockHolder h(Static::pageheap_lock());
    Static::pageheap()->GetSmallSpanStatsLocked(&small);
    Static::pageheap()->GetLargeSpanStatsLocked(&large);
  }

  // large spans: mapped
  MallocExtension::FreeListInfo span_info;
  span_info.type = kLargeSpanType;
  span_info.max_object_size = (std::numeric_limits<size_t>::max)();
  span_info.min_object_size = kMaxPages << kPageShift;
  span_info.total_bytes_free = large.normal_pages << kPageShift;
  v->push_back(span_info);

  // large spans: unmapped
  span_info.type = kLargeUnmappedSpanType;
  span_info.total_bytes_free = large.returned_pages << kPageShift;
  v->push_back(span_info);

  // small spans
  for (int s = 1; s <= kMaxPages; s++) {
    MallocExtension::FreeListInfo i;
    i.max_object_size = (s << kPageShift);
    i.min_object_size = ((s - 1) << kPageShift);

    i.type = kPageHeapType;
    i.total_bytes_free = (s << kPageShift) * small.normal_length[s - 1];
    v->push_back(i);

    i.type = kPageHeapUnmappedType;
    i.total_bytes_free = (s << kPageShift) * small.returned_length[s - 1];
    v->push_back(i);
  }
}


static ALWAYS_INLINE size_t align_size_up(size_t size, size_t align) {
  ASSERT(align <= kPageSize);
  size_t new_size = (size + align - 1) & ~(align - 1);
  if (PREDICT_FALSE(new_size == 0)) {
    // Note, new_size == 0 catches both integer overflow and size
    // being 0.
    if (size == 0) {
      new_size = align;
    } else {
      new_size = size;
    }
  }
  return new_size;
}

// Puts in *cl size class that is suitable for allocation of size bytes with
// align alignment. Returns true if such size class exists and false otherwise.
static bool size_class_with_alignment(size_t size, size_t align, uint32_t* cl) {
  if (PREDICT_FALSE(align > kPageSize)) {
    return false;
  }
  size = align_size_up(size, align);
  if (PREDICT_FALSE(!Static::sizemap()->GetSizeClass(size, cl))) {
    return false;
  }
  ASSERT((Static::sizemap()->class_to_size(*cl) & (align - 1)) == 0);
  return true;
}

// nallocx slow path. Moved to a separate function because
// ThreadCache::InitModule is not inlined which would cause nallocx to
// become non-leaf function with stack frame and stack spills.
static ATTRIBUTE_NOINLINE size_t nallocx_slow(size_t size, size_t align) {
  ThreadCache::EnsureMallocInitialized();

  uint32_t cl;
  bool ok = size_class_with_alignment(size, align, &cl);
  if (ok) {
    return Static::sizemap()->ByteSizeForClass(cl);
  } else {
    Length pages = tcmalloc::pages(size);
    pages = Static::pageheap()->RoundUpSize(pages);
    return pages << kPageShift;
  }
}

// nallocx of tcmalloc proper (i.e. ignoring overlays). align is as
// in AllocOps::NAllocX (0 means default alignment).
static ALWAYS_INLINE size_t nallocx_no_overlay(size_t size, size_t align) {
  if (PREDICT_FALSE(align != 0)) {
    return nallocx_slow(size, align);
  }
  uint32_t cl;
  // size class 0 is only possible if malloc is not yet initialized
  if (Static::sizemap()->GetSizeClass(size, &cl) && cl != 0) {
    return Static::sizemap()->ByteSizeForClass(cl);
  } else {
    return nallocx_slow(size, 1);
  }
}

namespace tcmalloc {

ATTRIBUTE_NOINLINE size_t dispatch_nallocx(size_t size, size_t align, const AllocOps* overlay) {
  return overlay->NAllocX(size, align);
}

ATTRIBUTE_NOINLINE size_t dispatch_usable_size(const void* ptr, const AllocOps* overlay) {
  ASSERT(ptr != nullptr);
  // Like everything else, emergency pointers are handled before
  // overlays.
  if (PREDICT_FALSE(IsEmergencyPtr(ptr))) {
    return EmergencyAllocatedSize(ptr);
  }
  return overlay->UsableSize(ptr);
}

}  // namespace tcmalloc

// The nallocx function allocates no memory, but it performs the same size
// computation as the malloc function, and returns the real size of the
// allocation that would result from the equivalent malloc function call.
// nallocx is a malloc extension originally implemented by jemalloc:
// http://www.unix.com/man-page/freebsd/3/nallocx/
extern "C" PERFTOOLS_DLL_DECL size_t tc_nallocx(size_t size, int flags) {
  // MALLOCX_LG_ALIGN is the only flag we support
  size_t align = PREDICT_FALSE(flags != 0) ? size_t{1} << (flags & 0x3f) : 0;
  if (const AllocOps* overlay = tcmalloc::ActiveOverlay(); PREDICT_FALSE(overlay != nullptr)) {
    return tcmalloc::dispatch_nallocx(size, align, overlay);
  }
  return nallocx_no_overlay(size, align);
}

extern "C" PERFTOOLS_DLL_DECL size_t nallocx(size_t size, int flags)
#ifdef TC_ALIAS
    TC_ALIAS(tc_nallocx);
#else
{
  return tc_nallocx(size, flags);
}
#endif

size_t TCMallocImplementation::GetEstimatedAllocatedSize(size_t size) { return tc_nallocx(size, 0); }

// The constructor allocates an object to ensure that initialization
// runs before main(), and therefore we do not have a chance to become
// multi-threaded before initialization.  We also create the TSD key
// here.  Presumably by the time this constructor runs, runtime is in
// good enough shape to handle tcmalloc::CreateTlsKey().
//
// The destructor prints stats when the program exits.
static int tcmallocguard_refcount;
TCMallocGuard::TCMallocGuard() {
  if (tcmallocguard_refcount++ > 0) {
    return;
  }

#ifndef WIN32_OVERRIDE_ALLOCATORS
  ReplaceSystemAlloc();               // defined in libc_override_*.h
  (void)MallocExtension::instance();  // make sure malloc extension is constructed
  tc_free(tc_malloc(1));
#endif  // !WIN32_OVERRIDE_ALLOCATORS

  ThreadCachePtr::InitThreadCachePtrLate();
  tc_free(tc_malloc(1));
}

TCMallocGuard::~TCMallocGuard() {
  if (--tcmallocguard_refcount == 0) {
    const char* env = nullptr;
    if (!RunningOnValgrind()) {
      // Valgrind uses it's own malloc so we cannot do MALLOCSTATS
      env = tcmalloc::GetEnv("MALLOCSTATS");
    }
    if (env != nullptr) {
      int level = atoi(env);
      if (level < 1) level = 1;
      PrintStats(level);
    }
  }
}

static TCMallocGuard module_enter_exit_hook;


static tcmalloc::StaticStorage<TCMallocImplementation> malloc_impl_storage;

void tcmalloc::SetupMallocExtension() { tcmalloc::ReplaceMallocExtension(malloc_impl_storage.Construct()); }


//-------------------------------------------------------------------
// Helpers for the exported routines below
//-------------------------------------------------------------------

static ATTRIBUTE_UNUSED bool CheckCachedSizeClass(void* ptr) {
  PageID p = reinterpret_cast<uintptr_t>(ptr) >> kPageShift;
  uint32_t cached_value;
  if (!Static::pageheap()->TryGetSizeClass(p, &cached_value)) {
    return true;
  }
  return cached_value == Static::pageheap()->GetDescriptor(p)->sizeclass;
}

static ALWAYS_INLINE void* CheckedMallocResult(void* result) {
  ASSERT(result == nullptr || CheckCachedSizeClass(result));
  return result;
}

static ALWAYS_INLINE void* SpanToMallocResult(Span* span) {
  return CheckedMallocResult(reinterpret_cast<void*>(span->start << kPageShift));
}

static void* DoSampledAllocation(size_t size) {
#ifndef NO_TCMALLOC_SAMPLES
  // Grab the stack trace outside the heap lock
  StackTrace tmp;
  tmp.depth = tcmalloc::GrabBacktrace(tmp.stack, tcmalloc::kMaxStackDepth, 1);
  tmp.size = size;

  // Allocate span
  auto pages = tcmalloc::pages(size == 0 ? 1 : size);
  Span* span = Static::pageheap()->New(pages);
  if (PREDICT_FALSE(span == nullptr)) {
    return nullptr;
  }

  SpinLockHolder h(Static::pageheap_lock());

  // Allocate stack trace
  StackTrace* stack = Static::stacktrace_allocator()->New();
  if (PREDICT_TRUE(stack != nullptr)) {
    *stack = tmp;
    span->sample = 1;
    span->objects = stack;
    tcmalloc::DLL_Prepend(Static::sampled_objects(), span);
  }

  return SpanToMallocResult(span);
#else
  abort();
#endif
}

namespace {

enum OOMKind {
  kMallocOOM,   // oom handling for malloc() (respects tc_new_mode if set)
  kThrowOOM,    // normal throwing oom, with new handler
  kNoThrowOOM,  // nothrow variants
  kMallocOOMSkipNewHandler, // see tc_malloc_skip_new_handler
};

ATTRIBUTE_NOINLINE void* HandleOOM(OOMKind oom_kind, tcmalloc::FunctionRef<void*()> retry) {
  // We hit out of memory condition, usually if it happens we've
  // called sbrk or mmap and failed, and thus errno is set. But there
  // is support for setting up custom system allocator or setting up
  // page heap size limit, in which cases errno may remain
  // untouched.
  //
  // So we set errno here. C++ operator new doesn't require ENOMEM to
  // be set, but doesn't forbid it too (and often C++ oom does happen
  // with ENOMEM set).
  errno = ENOMEM;
  if ((oom_kind == kMallocOOM && !tc_new_mode) || oom_kind == kMallocOOMSkipNewHandler) {
    // We're out of memory in C library function (malloc etc) and no
    // "new mode" forced on us. Just return nullptr
    return nullptr;
  }

  // we're OOM in operator new or "new mode" is set. We might have to
  // call new_handler and maybe retry allocation.
  const bool nothrow = (oom_kind != kThrowOOM);

  for (;;) {
    // Get the current new handler.  NB: this function is not
    // thread-safe.  We make a feeble stab at making it so here, but
    // this lock only protects against tcmalloc interfering with
    // itself, not with other libraries calling set_new_handler.
    std::new_handler nh = std::get_new_handler();
#if __cpp_exceptions
    // If no new_handler is established, the allocation failed.
    if (!nh) {
      if (nothrow) {
        return nullptr;
      }
      throw std::bad_alloc();
    }
    // Otherwise, try the new_handler.  If it returns, retry the
    // allocation.  If it throws std::bad_alloc, fail the allocation.
    // if it throws something else, don't interfere.
    try {
      (*nh)();
    } catch (const std::bad_alloc&) {
      if (!nothrow) throw;
      return nullptr;
    }
#else
    if (!nh) {
      if (nothrow) {
        return nullptr;
      }
      Log(kCrash, __FILE__, __LINE__, "C++ OOM in -fno-exceptions case");
    }
    // Since exceptions are disabled, we don't really know if new_handler
    // failed.  Assume it will abort if it fails.
    (*nh)();
#endif  // !__cpp_exceptions

    // we get here if new_handler returns successfully. So we retry
    // allocation.
    if (void* rv = retry(); rv != nullptr) {
      return rv;
    }

    // if allocation failed again we go to next loop iteration
  }
}

static void ReportLargeAlloc(Length num_pages, void* result) {
  StackTrace stack;
  stack.depth = tcmalloc::GrabBacktrace(stack.stack, tcmalloc::kMaxStackDepth, 1);

  static const int N = 1000;
  char buffer[N];
  TCMalloc_Printer printer(buffer, N);
  printer.printf("tcmalloc: large alloc %" PRIu64 " bytes == %p @ ", static_cast<uint64_t>(num_pages) << kPageShift,
                 result);
  for (int i = 0; i < stack.depth; i++) {
    printer.printf(" %p", stack.stack[i]);
  }
  printer.printf("\n");
  auto unused = write(STDERR_FILENO, buffer, strlen(buffer));
  (void)unused;
}

static bool should_report_large(Length num_pages) {
#ifdef ENABLE_LARGE_ALLOC_REPORT
// For windows, the printf we use to report large allocs is
// potentially dangerous: it could cause a malloc that would cause an
// infinite loop.  So by default we set the threshold to a huge number
// on windows, so this bad situation will never trigger.  You can
// always set TCMALLOC_LARGE_ALLOC_REPORT_THRESHOLD manually if you
// want this functionality.
#ifdef _WIN32
  constexpr auto kDefaultLargeAllocReportThreshold = int64_t{1} << 62;
#else
  constexpr auto kDefaultLargeAllocReportThreshold = int64_t{1} << 30;
#endif

  // Note, our 'reporting threshold setting' is 64-bit, but we can
  // only afford size_t threshold variable. I.e. some 32-bit machines
  // don't support 64-bit atomics. So some care is taken to cast etc.
  static std::atomic<size_t> large_alloc_threshold;
  size_t threshold = large_alloc_threshold.load(std::memory_order_relaxed);

  if (threshold == 0) {
    int64_t value = tcmalloc::commandlineflags::StringToLongLong(
        tcmalloc::GetEnv("TCMALLOC_LARGE_ALLOC_REPORT_THRESHOLD"), kDefaultLargeAllocReportThreshold);
    if (value < 0) {
      // Negative limit means disable reporting
      value = std::numeric_limits<size_t>::max();
    }
    value = std::max<int64_t>(kPageSize, value);

    if (sizeof(size_t) < sizeof(int64_t)) {
      // On 32-bit machines size_t is narrower than int64_t. So lets
      // make limits larger than size_t's max (i.e. overflowing 32-bit
      // unsigned int) to be infinity.
      value = std::min<int64_t>(value, std::numeric_limits<size_t>::max());
    }

    threshold = static_cast<ssize_t>(value);
    large_alloc_threshold.store(threshold);  // harmless to race
  }

  do {
    if (PREDICT_TRUE(num_pages < (threshold >> kPageShift))) {
      return false;
    }

    // Increase the threshold by 1/8 every time we generate a report.
    size_t new_threshold = threshold + threshold / 8;
    if (new_threshold < threshold) {
      new_threshold = std::numeric_limits<size_t>::max();
    }

    // Also make new threshold at least as big as the allocation that
    // triggered the reporting.
    new_threshold = std::max<size_t>(new_threshold, num_pages << kPageShift);

    if (large_alloc_threshold.compare_exchange_strong(threshold, new_threshold, std::memory_order_relaxed,
                                                      std::memory_order_relaxed)) {
      return true;
    }
  } while (true);

#endif
  return false;
}

// Helper for do_malloc().
static void* do_malloc_pages(ThreadCache* heap, size_t size) {
  void* result;

  Length num_pages = tcmalloc::pages(size);

  // NOTE: we're passing original size here as opposed to rounded-up
  // size as we do in do_malloc_small. The difference is small here
  // (at most 4k out of at least 256k). And not rounding up saves us
  // from possibility of overflow, which rounding up could produce.
  //
  // See https://github.com/gperftools/gperftools/issues/723
  if (heap->SampleAllocation(size)) {
    result = DoSampledAllocation(size);
  } else {
    Span* span = Static::pageheap()->New(num_pages);
    result = (PREDICT_FALSE(span == nullptr) ? nullptr : SpanToMallocResult(span));
  }

  if (should_report_large(num_pages)) {
    ReportLargeAlloc(num_pages, result);
  }
  return result;
}

static void* nop_oom_handler(size_t size) { return nullptr; }

ALWAYS_INLINE void* do_malloc(size_t size) {
  // note: it will force initialization of malloc if necessary
  ThreadCachePtr cache_ptr = ThreadCachePtr::Grab();
  if (PREDICT_FALSE(cache_ptr.IsEmergencyMallocEnabled())) {
    return tcmalloc::EmergencyMalloc(size);
  }

  uint32_t cl;

  ASSERT(Static::IsInited());
  ASSERT(cache_ptr.get() != nullptr);

  if (PREDICT_FALSE(!Static::sizemap()->GetSizeClass(size, &cl))) {
    return do_malloc_pages(cache_ptr.get(), size);
  }

  size_t allocated_size = Static::sizemap()->class_to_size(cl);
  if (PREDICT_FALSE(cache_ptr->SampleAllocation(allocated_size))) {
    return DoSampledAllocation(size);
  }

  // The common case, and also the simplest.  This just pops the
  // size-appropriate freelist, after replenishing it if it's empty.
  return CheckedMallocResult(cache_ptr->Allocate(allocated_size, cl, nop_oom_handler));
}

ALWAYS_INLINE void* do_malloc_or_cpp_alloc(size_t size) {
  void* rv = do_malloc(size);
  if (PREDICT_TRUE(rv != nullptr)) {
    return rv;
  }
  return HandleOOM(kMallocOOM, [size] () { return do_malloc(size); });
}

// If ptr is nullptr, do nothing.  Otherwise invoke the given function.
inline void free_null_or_invalid(void* ptr, void (*invalid_free_fn)(void*)) {
  if (ptr != nullptr) {
    (*invalid_free_fn)(ptr);
  }
}

static ATTRIBUTE_NOINLINE void do_free_pages(Span* span, void* ptr) {
  // Check to see if the object is in use.
  CHECK_CONDITION_PRINT(span->location == Span::IN_USE, "Object was not in-use");
  CHECK_CONDITION_PRINT(span->start << kPageShift == reinterpret_cast<uintptr_t>(ptr),
                        "Pointer is not pointing to the start of a span");

  Static::pageheap()->PrepareAndDelete(span, [&]() {
    if (span->sample) {
      StackTrace* st = reinterpret_cast<StackTrace*>(span->objects);
      tcmalloc::DLL_Remove(span);
      Static::stacktrace_allocator()->Delete(st);
      span->objects = nullptr;
    }
  });
}

#ifndef NDEBUG
// note, with sized deletions we have no means to support win32
// behavior where we detect "not ours" points and delegate them native
// memory management. This is because nature of sized deletes
// bypassing addr -> size class checks. So in this validation code we
// also assume that sized delete is always used with "our" pointers.
bool ValidateSizeHint(void* ptr, size_t size_hint) {
  const PageID p = reinterpret_cast<uintptr_t>(ptr) >> kPageShift;
  Span* span = Static::pageheap()->GetDescriptor(p);
  uint32_t cl = 0;
  Static::sizemap()->GetSizeClass(size_hint, &cl);
  return (span->sizeclass == cl);
}
#endif

// Helper for the object deletion (free, delete, etc.).  Inputs:
//   ptr is object to be freed
//   invalid_free_fn is a function that gets invoked on certain "bad frees"
//
// We can usually detect the case where ptr is not pointing to a page that
// tcmalloc is using, and in those cases we invoke invalid_free_fn.
ALWAYS_INLINE
void do_free_with_callback(void* ptr, void (*invalid_free_fn)(void*), bool use_hint, size_t size_hint) {
  ThreadCache* heap = ThreadCachePtr::GetIfPresent();

  const PageID p = reinterpret_cast<uintptr_t>(ptr) >> kPageShift;
  uint32_t cl;

  ASSERT(!use_hint || ValidateSizeHint(ptr, size_hint));

  if (!use_hint || PREDICT_FALSE(!Static::sizemap()->GetSizeClass(size_hint, &cl))) {
    // if we're in sized delete, but size is too large, no need to
    // probe size cache
    bool cache_hit = !use_hint && Static::pageheap()->TryGetSizeClass(p, &cl);
    if (PREDICT_FALSE(!cache_hit)) {
      Span* span = Static::pageheap()->GetDescriptor(p);
      if (PREDICT_FALSE(!span)) {
        // span can be nullptr because the pointer passed in is nullptr or invalid
        // (not something returned by malloc or friends), or because the
        // pointer was allocated with some other allocator besides
        // tcmalloc.  The latter can happen if tcmalloc is linked in via
        // a dynamic library, but is not listed last on the link line.
        // In that case, libraries after it on the link line will
        // allocate with libc malloc, but free with tcmalloc's free.
        free_null_or_invalid(ptr, invalid_free_fn);
        return;
      }
      cl = span->sizeclass;
      if (PREDICT_FALSE(cl == 0)) {
        ASSERT(reinterpret_cast<uintptr_t>(ptr) % kPageSize == 0);
        ASSERT(span != nullptr && span->start == p);
        do_free_pages(span, ptr);
        return;
      }
      if (!use_hint) {
        Static::pageheap()->SetCachedSizeClass(p, cl);
      }
    }
  }

  if (PREDICT_TRUE(heap != nullptr)) {
    ASSERT(Static::IsInited());
    // If we've hit initialized thread cache, so we're done.
    heap->Deallocate(ptr, cl);
    return;
  }

  if (PREDICT_FALSE(!Static::IsInited())) {
    // if free was called very early we've could have missed the case
    // of invalid or nullptr free. I.e. because probing size classes
    // cache could return bogus result (cl = 0 as of this
    // writing). But since there is no way we could be dealing with
    // ptr we've allocated, since successfull malloc implies IsInited,
    // we can just call "invalid free" handling code.
    free_null_or_invalid(ptr, invalid_free_fn);
    return;
  }

  // Otherwise, delete directly into central cache
  tcmalloc::SLL_SetNext(ptr, nullptr);
  Static::central_cache()[cl].InsertRange(ptr, ptr, 1);
}

// The default "do_free" that uses the default callback.
ALWAYS_INLINE void do_free(void* ptr) { return do_free_with_callback(ptr, &InvalidFree, false, 0); }

// NOTE: some logic here is duplicated in GetOwnership (above), for
// speed.  If you change this function, look at that one too.
inline size_t GetSizeWithCallback(const void* ptr, size_t (*invalid_getsize_fn)(const void*)) {
  if (ptr == nullptr) return 0;
  const PageID p = reinterpret_cast<uintptr_t>(ptr) >> kPageShift;
  uint32_t cl;
  if (Static::pageheap()->TryGetSizeClass(p, &cl)) {
    return Static::sizemap()->ByteSizeForClass(cl);
  }

  const Span* span = Static::pageheap()->GetDescriptor(p);
  if (PREDICT_FALSE(span == nullptr)) {  // means we do not own this memory
    return (*invalid_getsize_fn)(ptr);
  }

  if (span->sizeclass != 0) {
    return Static::sizemap()->ByteSizeForClass(span->sizeclass);
  }

  if (span->sample) {
    size_t orig_size = reinterpret_cast<StackTrace*>(span->objects)->size;
    return nallocx_no_overlay(orig_size, 0);
  }

  return span->length << kPageShift;
}

// This lets you call back to a given function pointer if ptr is invalid.
// It is used primarily by windows code which wants a specialized callback.
ALWAYS_INLINE void* do_realloc_with_callback(void* old_ptr, size_t new_size, void (*invalid_free_fn)(void*),
                                             size_t (*invalid_get_size_fn)(const void*)) {
  size_t currently_usable = GetSizeWithCallback(
      old_ptr, +[](const void* invalid_ptr) -> size_t {
        // If we're passed "invalid" object, have free step handle
        // either falling back to "pre-patch" msvc runtime, or reporting
        // invalid free. Returning 0 makes us bypass "keep in place"
        // option.
        return 0;
      });

  if (nallocx_no_overlay(new_size, 0) == currently_usable) {
    // Note: we're skipping sampling updates because we consider this
    // "allocation" 0-cost.
    return old_ptr;
  }

  void* new_ptr = do_malloc_or_cpp_alloc(new_size);
  if (new_ptr == nullptr) {
    // NOTE: Setting ENOMEM or any other kind of OOM handling has been
    // done in the do_malloc_or_cpp_alloc thingy.
    return nullptr;
  }

  if (currently_usable == 0) {
    // We had the "not our chunk of memory" case when fetching
    // currently_usable size. So lets get real old size so that memcpy
    // below is handled correctly.
    currently_usable = invalid_get_size_fn(old_ptr);
  }

  memcpy(new_ptr, old_ptr, std::min(currently_usable, new_size));

  // We could use a variant of do_free() that leverages the fact that
  // we already know the sizeclass of old_ptr.  The benefit would be
  // small, so don't bother.
  do_free_with_callback(old_ptr, invalid_free_fn, false, 0);
  return new_ptr;
}

static ALWAYS_INLINE void* do_memalign_pages(size_t align, size_t size) {
  ASSERT((align & (align - 1)) == 0);
  ASSERT(align > kPageSize);
  if (size + align < size) return nullptr;  // Overflow

  if (PREDICT_FALSE(Static::pageheap() == nullptr)) ThreadCache::InitModule();

  // Allocate at least one byte to avoid boundary conditions below
  if (size == 0) size = 1;

  // We will allocate directly from the page heap
  Span* span = Static::pageheap()->NewAligned(tcmalloc::pages(size), tcmalloc::pages(align));
  if (span == nullptr) {
    // errno was set inside page heap as necessary.
    return nullptr;
  }

  return SpanToMallocResult(span);
}

// Helpers for use by exported routines below:

inline void do_malloc_stats() { PrintStats(1); }

inline int do_mallopt(int cmd, int value) {
  return 1;  // Indicates error
}

#if GPERFTOOLS_HAS_MALLINFO2 || GPERFTOOLS_HAS_MALLINFO
template <typename Mallinfo>
inline Mallinfo do_mallinfo() {
  TCMallocStats stats;
  ExtractStats(&stats, nullptr, nullptr, nullptr);

  // Just some of the fields are filled in.
  Mallinfo info;
  memset(&info, 0, sizeof(info));

  // Note, struct mallinfo contains "int" fields, so some of the size
  // values will be truncated. But thankfully we also have
  // mallinfo2. We're able to produce code for both of those variants.
  using inttp = decltype(info.arena);  // int or size_t in practice

  info.arena = static_cast<inttp>(stats.pageheap.system_bytes);
  info.fsmblks = static_cast<inttp>(stats.thread_bytes + stats.central_bytes + stats.transfer_bytes);
  info.fordblks = static_cast<inttp>(stats.pageheap.free_bytes + stats.pageheap.unmapped_bytes);
  info.uordblks = static_cast<inttp>(stats.pageheap.system_bytes - stats.thread_bytes - stats.central_bytes -
                                     stats.transfer_bytes - stats.pageheap.free_bytes - stats.pageheap.unmapped_bytes);

  return info;
}
#endif  // GPERFTOOLS_HAS_MALLINFO{,2}

}  // end unnamed namespace

// As promised, the definition of this function, declared above.
size_t TCMallocImplementation::GetAllocatedSize(const void* ptr) {
  if (ptr == nullptr) return 0;
  if (const AllocOps* overlay = tcmalloc::ActiveOverlay(); PREDICT_FALSE(overlay != nullptr)) {
    // Note, we cannot assert ownership here. Pointers handed out by
    // overlays may point anywhere inside base's chunks, and base's
    // GetOwnership only recognizes first and last pages of large
    // spans. Overlays check their pointers themselves.
    return tcmalloc::dispatch_usable_size(ptr, overlay);
  }
  ASSERT(GetOwnership(ptr) != TCMallocImplementation::kNotOwned);
  return GetSizeWithCallback(ptr, &InvalidGetAllocatedSize);
}

void TCMallocImplementation::MarkThreadBusy() {
  // Allocate to force the creation of a thread cache, but avoid
  // invoking any hooks.
  do_free(do_malloc(0));
}

//-------------------------------------------------------------------
// Exported routines
//-------------------------------------------------------------------

extern "C" PERFTOOLS_DLL_DECL const char* tc_version(int* major, int* minor, const char** patch) PERFTOOLS_NOTHROW {
  if (major) *major = TC_VERSION_MAJOR;
  if (minor) *minor = TC_VERSION_MINOR;
  if (patch) *patch = TC_VERSION_PATCH;
  return TC_VERSION_STRING;
}

// This function behaves similarly to MSVC's _set_new_mode.
// If flag is 0 (default), calls to malloc will behave normally.
// If flag is 1, calls to malloc will behave like calls to new,
// and the std_new_handler will be invoked on failure.
// Returns the previous mode.
extern "C" PERFTOOLS_DLL_DECL int tc_set_new_mode(int flag) PERFTOOLS_NOTHROW {
  int old_mode = tc_new_mode;
  tc_new_mode = flag;
  return old_mode;
}

extern "C" PERFTOOLS_DLL_DECL int tc_query_new_mode() PERFTOOLS_NOTHROW { return tc_new_mode; }

namespace tcmalloc {
void* TestingPortalImpl::RunReallocWithCallback(void* old_ptr, size_t new_size, void (*invalid_free_fn)(void*),
                                                size_t (*invalid_get_size_fn)(const void*)) {
  // NOTE: this is only for testing, so it ignores overlays.
  return do_realloc_with_callback(old_ptr, new_size, invalid_free_fn, invalid_get_size_fn);
}

void* BaseMalloc(size_t size, size_t align, uint32_t) {
  if (align > kPageSize) {
    return do_memalign_pages(align, size);
  }
  size = align ? align_size_up(size, align) : size;
  return do_malloc(size);
}
void BaseFree(void* ptr, size_t size_hint, size_t align, uint32_t flags) {
  // We don't use size hint here, but we do check it (just like
  // non-overlay sized free path does). Aligned case is skipped, since
  // BaseMalloc may round size up to alignment (see also
  // free_fast_path).
  ASSERT(!AllocFlagsHasSized(flags) || AllocFlagsHasAligned(flags) || ValidateSizeHint(ptr, size_hint));
  do_free(ptr);
}
void* BaseReallocKeepOld(void* ptr, size_t new_size) {
  // Same as do_realloc_with_callback, but without OOM handling,
  // without invalid pointers handling (overlays only get pointers
  // they handed out) and without freeing old chunk (see AllocOps).
  size_t currently_usable = BaseUsableSize(ptr);
  if (currently_usable == BaseNAllocX(new_size, 0)) {
    return ptr;
  }
  void* new_ptr = do_malloc(new_size);
  if (PREDICT_FALSE(new_ptr == nullptr)) {
    return nullptr;
  }
  memcpy(new_ptr, ptr, std::min(currently_usable, new_size));
  return new_ptr;
}
size_t BaseNAllocX(size_t size, size_t align) { return nallocx_no_overlay(size, align); }
size_t BaseUsableSize(const void* ptr) { return GetSizeWithCallback(ptr, &InvalidGetAllocatedSize); }
bool BaseOwns(const void* ptr) { return IsOwnedByUs(ptr); }

static const AllocOps* InitialGetUnderlying() {
  // Note: plain, unlocked update of active_overlay. We get here only on
  // the very first malloc call(s), i.e. early in process lifetime
  // when we expect no threads. So there are no concurrent new/delete hook
  // (un)registrations (UpdateActiveOverlayLocked) to race with.
  if (active_overlay == &initial_ops) active_overlay = nullptr;
  ThreadCache::EnsureMallocInitialized();
  const AllocOps* overlay = active_overlay;
  if (!overlay) overlay = &base_ops;
  return overlay;
}

void* InitialMalloc(size_t size, size_t align, uint32_t flags) {
  return InitialGetUnderlying()->Malloc(size, align, flags);
}
void InitialFree(void* ptr, size_t size_hint, size_t align, uint32_t flags) {
  return InitialGetUnderlying()->Free(ptr, size_hint, align, flags);
}
void* InitialReallocKeepOld(void* ptr, size_t new_size) {
  return InitialGetUnderlying()->ReallocKeepOld(ptr, new_size);
}
size_t InitialNAllocX(size_t size, size_t align) {
  return InitialGetUnderlying()->NAllocX(size, align);
}
size_t InitialUsableSize(const void* ptr) {
  return InitialGetUnderlying()->UsableSize(ptr);
}
bool InitialOwns(const void* ptr) {
  return InitialGetUnderlying()->Owns(ptr);
}

void* HooksOverlayMalloc(size_t size, size_t align, uint32_t flags) {
  void* ret = top_ops->Malloc(size, align, flags);
  InvokeNewHook(ret, size);
  return ret;
}
void HooksOverlayFree(void* ptr, size_t size_hint, size_t align, uint32_t flags) {
  InvokeDeleteHook(ptr);
  top_ops->Free(ptr, size_hint, align, flags);
}
void* HooksOverlayReallocKeepOld(void* ptr, size_t new_size) {
  void* ret = top_ops->ReallocKeepOld(ptr, new_size);
  if (ret == ptr) {
    // In place: report the size change as delete + new of the same
    // pointer.
    InvokeDeleteHook(ptr);
    InvokeNewHook(ptr, new_size);
  } else if (ret != nullptr) {
    // Moved. Old chunk is still allocated (see AllocOps), and its
    // delete hook runs when dispatcher frees it (via our Free), before
    // it can be reused.
    InvokeNewHook(ret, new_size);
  }
  return ret;
}
size_t HooksOverlayNAllocX(size_t size, size_t align) {
  return top_ops->NAllocX(size, align);
}
size_t HooksOverlayUsableSize(const void* ptr) {
  return top_ops->UsableSize(ptr);
}
bool HooksOverlayOwns(const void* ptr) {
  return top_ops->Owns(ptr);
}

}  // namespace tcmalloc


// CAVEAT: The code structure below ensures that MallocHook methods are always
//         called from the stack frame of the invoked allocation function.
//         heap-checker.cc depends on this to start a stack trace from
//         the call to the (de)allocation function.

namespace tcmalloc {

// tcmalloc::allocate_full is called by fast-path malloc when some
// complex handling is needed (such as fetching object from central
// freelist or malloc sampling). It contains all 'operator new' logic,
// as opposed to malloc_fast_path which only deals with important
// subset of cases.
//
// Note that this is under tcmalloc namespace so that pprof
// can automatically filter it out of growthz/heapz profiles.
template <OOMKind OOM>
ATTRIBUTE_NOINLINE void* allocate_full(size_t size) {
  void* p = do_malloc(size);
  if (PREDICT_FALSE(p == nullptr)) {
    p = HandleOOM(OOM, [size] () { return do_malloc(size); });
  }
  return CheckedMallocResult(p);
}

ATTRIBUTE_NOINLINE void* memalign_pages(size_t align, size_t size, OOMKind oom) {
  void* rv = do_memalign_pages(align, size);
  if (PREDICT_FALSE(rv == nullptr)) {
    rv = HandleOOM(oom, [&] () { return do_memalign_pages(align, size); });
  }
  return CheckedMallocResult(rv);
}

template <OOMKind OOM>
ATTRIBUTE_NOINLINE void* dispatch_malloc(size_t size, size_t align, uint32_t flags, const AllocOps* overlay) {
  ASSERT(overlay != nullptr);  // callers invoke us when overlay is non-null

  // grabbing cache_ptr is potentially redundant. We're not using
  // actual ThreadCache* obtained here. But it checks for the (very
  // unlikely) case of emergency malloc mode.
  if constexpr (kUseEmergencyMalloc) {
    ThreadCachePtr cache_ptr = ThreadCachePtr::Grab();
    if (cache_ptr.IsEmergencyMallocEnabled()) {
      // NOTE: emergency malloc doesn't support memalign. And non-hooked
      // memalign path doesn't handle emergency mode correctly as
      // well. It is not worth the complexity. So we duplicate this
      // thinking here, by silently ignoring alignment when in emergency
      // mode.
      return EmergencyMalloc(size);
    }
  }

  void* ptr = overlay->Malloc(size, align, flags);
  if (PREDICT_FALSE(ptr == nullptr)) {
    ptr = HandleOOM(OOM, [&] () { return overlay->Malloc(size, align, flags); });
  }
  // See AllocOps
  ASSERT(ptr == nullptr || overlay->UsableSize(ptr) == overlay->NAllocX(size, align));
  return ptr;
}

template <uint32_t kFlags>
ATTRIBUTE_NOINLINE void dispatch_free(void* ptr, size_t size_hint, size_t align, const AllocOps* overlay) {
  ASSERT(overlay != nullptr);
  if (PREDICT_FALSE(ptr == nullptr)) {
    return;
  }
  // Note, free path must not trigger ThreadCache allocation because
  // free might be part of thread dying and running TLS destructors.
  if (IsEmergencyPtr(ptr)) {
    return EmergencyFree(ptr);
  }
  overlay->Free(ptr, size_hint, align, kFlags);
}

ATTRIBUTE_NOINLINE void* dispatch_realloc(void* old_ptr, size_t new_size, const AllocOps* overlay) {
  ASSERT(old_ptr != nullptr && new_size != 0);
  if (PREDICT_FALSE(tcmalloc::IsEmergencyPtr(old_ptr))) {
    return tcmalloc::EmergencyRealloc(old_ptr, new_size);
  }
  // NOTE: emergency ptr has been handled above and we're not yet
  // handling windows "invalid free goes to underlying heap".
  void* new_ptr = overlay->ReallocKeepOld(old_ptr, new_size);
  if (PREDICT_FALSE(new_ptr == nullptr)) {
    new_ptr = HandleOOM(kMallocOOM, [&] () { return overlay->ReallocKeepOld(old_ptr, new_size); });
    if (new_ptr == nullptr) {
      return nullptr;
    }
  }
  ASSERT(overlay->UsableSize(new_ptr) >= new_size);
  if (new_ptr != old_ptr) {
    // Moved. See AllocOps::ReallocKeepOld.
    overlay->Free(old_ptr, 0, 0, kKindMalloc);
  }
  return new_ptr;
}

}  // namespace tcmalloc

// This is quick, fast-path-only implementation of malloc/new. It is
// designed to only have support for fast-path. It checks if more
// complex handling is needed (such as a pageheap allocation or
// sampling) and only performs allocation if none of those uncommon
// conditions hold. When we have one of those odd cases it simply
// tail-calls to tcmalloc::allocate_full defined above.
//
// Such approach was found to be quite effective. Generated code for
// tc_{new,malloc} either succeeds quickly or tail-calls to
// allocate_full. Terseness of the source and lack of
// non-tail calls enables compiler to produce better code. Also
// produced code is short enough to enable effort-less human
// comprehension. Which itself led to elimination of various checks
// that were not necessary for fast-path.
template <OOMKind OOM>
void* malloc_fast_path_no_overlay(size_t size);

// kKind is passed to overlays (tcmalloc::kKindMalloc, kKindNew or
// kKindNewArray).
template <OOMKind OOM, uint32_t kKind>
ALWAYS_INLINE void* malloc_fast_path(size_t size) {
  if (const AllocOps* overlay = tcmalloc::ActiveOverlay(); PREDICT_FALSE(overlay != nullptr)) {
    return tcmalloc::dispatch_malloc<OOM>(size, 0, kKind, overlay);
  }
  return malloc_fast_path_no_overlay<OOM>(size);
}

template <OOMKind OOM>
ALWAYS_INLINE void* malloc_fast_path_no_overlay(size_t size) {
  ThreadCache* cache = ThreadCachePtr::GetIfPresent();

  if (PREDICT_FALSE(cache == nullptr)) {
    return tcmalloc::allocate_full<OOM>(size);
  }

  uint32_t cl;
  if (PREDICT_FALSE(!Static::sizemap()->GetSizeClass(size, &cl))) {
    return tcmalloc::allocate_full<OOM>(size);
  }

  size_t allocated_size = Static::sizemap()->ByteSizeForClass(cl);

  if (PREDICT_FALSE(!cache->TryRecordAllocationFast(allocated_size))) {
    return tcmalloc::allocate_full<OOM>(size);
  }

  return CheckedMallocResult(cache->Allocate(allocated_size, cl,
                                             [] (size_t size) -> void* {
                                               return HandleOOM(OOM, [size] () { return do_malloc(size); });
                                             }));
}

template <OOMKind OOM, uint32_t kKind>
ALWAYS_INLINE void* memalign_fast_path(size_t align, size_t size) {
  if (const AllocOps* overlay = tcmalloc::ActiveOverlay(); PREDICT_FALSE(overlay != nullptr)) {
    return tcmalloc::dispatch_malloc<OOM>(size, align, kKind | tcmalloc::kAligned, overlay);
  }

  if (PREDICT_FALSE(align > kPageSize)) {
    return tcmalloc::memalign_pages(align, size, OOM);
  }

  // Everything with alignment <= kPageSize we can easily delegate to
  // regular malloc

  return malloc_fast_path_no_overlay<OOM>(align_size_up(size, align));
}

extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void* tc_malloc(size_t size) PERFTOOLS_NOTHROW {
  return malloc_fast_path<kMallocOOM, tcmalloc::kKindMalloc>(size);
}

// kFlags (kind and kSized) as well as size_hint and align are only
// passed to overlays. Base free ignores them.
template <uint32_t kFlags>
ALWAYS_INLINE void free_fast_path(void* ptr, size_t size_hint, size_t align) {
  if constexpr (tcmalloc::AllocFlagsHasAligned(kFlags)) {
    ASSERT(align != 0);
  } else {
    ASSERT(align == 0);
  }

  if (const AllocOps* overlay = tcmalloc::ActiveOverlay(); PREDICT_FALSE(overlay != nullptr)) {
    return tcmalloc::dispatch_free<kFlags>(ptr, size_hint, align, overlay);
  }

#ifdef ENABLE_SIZED_DELETE
  // We keep size+aligned case simple. Those are rare, so we just
  // ignore the size (overlays still get full fidelity).
  constexpr bool can_do_sized = (tcmalloc::AllocFlagsHasSized(kFlags) && !tcmalloc::AllocFlagsHasAligned(kFlags));
#else
  constexpr bool can_do_sized = false;
#endif
  if constexpr (!can_do_sized) {
    return do_free(ptr);
  }

#ifndef NO_TCMALLOC_SAMPLES
  // if ptr is kPageSize-aligned, then it could be sampled allocation,
  // thus we don't trust hint and just do plain free. It also handles
  // nullptr for us.
  if (PREDICT_FALSE((reinterpret_cast<uintptr_t>(ptr) & (kPageSize - 1)) == 0)) {
    return do_free(ptr);
  }
#else
  if (PREDICT_FALSE(ptr == nullptr)) {
    return;
  }
#endif
  return do_free_with_callback(ptr, &InvalidFree, true, size_hint);
}

extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void tc_free(void* ptr) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindMalloc>(ptr, 0, 0);
}

extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void tc_free_sized(void* ptr, size_t size) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindMalloc | tcmalloc::kSized>(ptr, size, 0);
}

extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void tc_delete_sized(void* p, size_t size) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNew | tcmalloc::kSized>(p, size, 0);
}
extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void tc_deletearray_sized(void* p, size_t size) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNewArray | tcmalloc::kSized>(p, size, 0);
}

ALWAYS_INLINE void* do_calloc(size_t n, size_t elem_size) {
  // Overflow check
  const size_t size = n * elem_size;
  if (elem_size != 0 && size / elem_size != n) return nullptr;

  void* result = tc_malloc(size);

  if (result == nullptr) {
    return result;
  }

  size_t total_size = size;
  if (!tcmalloc::IsEmergencyPtr(result)) {
    // On windows we support recalloc (which was apparently
    // originally introduced in Irix). In order for recalloc to work
    // we need to zero-out not just the size we were asked for, but
    // entire usable size. See also
    // https://github.com/gperftools/gperftools/pull/994.
    //
    // But we can do it only when not dealing with emergency
    // malloc-ed memory.
    total_size = tc_nallocx(size, 0);
  }
  memset(result, 0, total_size);

  return result;
}

extern "C" PERFTOOLS_DLL_DECL void* tc_calloc(size_t n, size_t elem_size) PERFTOOLS_NOTHROW {
  return do_calloc(n, elem_size);
}

extern "C" PERFTOOLS_DLL_DECL void tc_cfree(void* ptr) PERFTOOLS_NOTHROW
#ifdef TC_ALIAS
    TC_ALIAS(tc_free);
#else
{
  free_fast_path<tcmalloc::kKindMalloc>(ptr, 0, 0);
}
#endif

extern "C" PERFTOOLS_DLL_DECL void* tc_realloc(void* old_ptr, size_t new_size) PERFTOOLS_NOTHROW {
  if (old_ptr == nullptr) {
    return tc_malloc(new_size);
  }
  if (new_size == 0) {
    tc_free(old_ptr);
    return nullptr;
  }

  if (const AllocOps* overlay = tcmalloc::ActiveOverlay(); PREDICT_FALSE(overlay != nullptr)) {
    return dispatch_realloc(old_ptr, new_size, overlay);
  }

  if (PREDICT_FALSE(tcmalloc::IsEmergencyPtr(old_ptr))) {
    return tcmalloc::EmergencyRealloc(old_ptr, new_size);
  }

  auto invalid_get_size = +[](const void* old_ptr) -> size_t {
    Log(kCrash, __FILE__, __LINE__, "Attempt to realloc invalid pointer", old_ptr);
    return 0;
  };
  return do_realloc_with_callback(old_ptr, new_size, &InvalidFree, invalid_get_size);
}

extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void* tc_new(size_t size) {
  return malloc_fast_path<kThrowOOM, tcmalloc::kKindNew>(size);
}

extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void* tc_new_nothrow(size_t size,
                                                                        const std::nothrow_t&) PERFTOOLS_NOTHROW {
  return malloc_fast_path<kNoThrowOOM, tcmalloc::kKindNew>(size);
}

extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void tc_delete(void* p) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNew>(p, 0, 0);
}

// Standard C++ library implementations define and use this
// (via ::operator delete(ptr, nothrow)).
// But it's really the same as normal delete, so we just do the same thing.
extern "C" PERFTOOLS_DLL_DECL void tc_delete_nothrow(void* p, const std::nothrow_t&) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNew>(p, 0, 0);
}

extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void* tc_newarray(size_t size) {
  return malloc_fast_path<kThrowOOM, tcmalloc::kKindNewArray>(size);
}

extern "C" PERFTOOLS_DLL_DECL void* tc_newarray_nothrow(size_t size, const std::nothrow_t&) PERFTOOLS_NOTHROW {
  return malloc_fast_path<kNoThrowOOM, tcmalloc::kKindNewArray>(size);
}

extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void tc_deletearray(void* p) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNewArray>(p, 0, 0);
}

extern "C" PERFTOOLS_DLL_DECL void tc_deletearray_nothrow(void* p, const std::nothrow_t&) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNewArray>(p, 0, 0);
}

extern "C" PERFTOOLS_DLL_DECL CACHELINE_ALIGNED_FN void* tc_memalign(size_t align, size_t size) PERFTOOLS_NOTHROW {
  return memalign_fast_path<kMallocOOM, tcmalloc::kKindMalloc>(align, size);
}

extern "C" PERFTOOLS_DLL_DECL int tc_posix_memalign(void** result_ptr, size_t align, size_t size) PERFTOOLS_NOTHROW {
  if (((align % sizeof(void*)) != 0) || ((align & (align - 1)) != 0) || (align == 0)) {
    return EINVAL;
  }

  void* result = tc_memalign(align, size);
  if (PREDICT_FALSE(result == nullptr)) {
    return ENOMEM;
  } else {
    *result_ptr = result;
    return 0;
  }
}

extern "C" PERFTOOLS_DLL_DECL void* tc_new_aligned(size_t size, std::align_val_t align) {
  return memalign_fast_path<kThrowOOM, tcmalloc::kKindNew>(static_cast<size_t>(align), size);
}

extern "C" PERFTOOLS_DLL_DECL void* tc_new_aligned_nothrow(size_t size, std::align_val_t align,
                                                           const std::nothrow_t&) PERFTOOLS_NOTHROW {
  return memalign_fast_path<kNoThrowOOM, tcmalloc::kKindNew>(static_cast<size_t>(align), size);
}

extern "C" PERFTOOLS_DLL_DECL void tc_delete_aligned(void* p, std::align_val_t align) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNew | tcmalloc::kAligned>(p, 0, static_cast<size_t>(align));
}

extern "C" PERFTOOLS_DLL_DECL void tc_delete_sized_aligned(void* p, size_t size,
                                                           std::align_val_t align) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNew | tcmalloc::kSized | tcmalloc::kAligned>(p, size, static_cast<size_t>(align));
}

extern "C" PERFTOOLS_DLL_DECL void tc_delete_aligned_nothrow(void* p, std::align_val_t align,
                                                             const std::nothrow_t&) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNew | tcmalloc::kAligned>(p, 0, static_cast<size_t>(align));
}

extern "C" PERFTOOLS_DLL_DECL void tc_free_aligned_sized(void* ptr, size_t align, size_t size) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindMalloc | tcmalloc::kSized | tcmalloc::kAligned>(ptr, size, align);
}

extern "C" PERFTOOLS_DLL_DECL void* tc_newarray_aligned(size_t size, std::align_val_t align) {
  return memalign_fast_path<kThrowOOM, tcmalloc::kKindNewArray>(static_cast<size_t>(align), size);
}

extern "C" PERFTOOLS_DLL_DECL void* tc_newarray_aligned_nothrow(size_t size, std::align_val_t align,
                                                                const std::nothrow_t& nt) PERFTOOLS_NOTHROW {
  return memalign_fast_path<kNoThrowOOM, tcmalloc::kKindNewArray>(static_cast<size_t>(align), size);
}

extern "C" PERFTOOLS_DLL_DECL void tc_deletearray_aligned(void* p, std::align_val_t align) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNewArray | tcmalloc::kAligned>(p, 0, static_cast<size_t>(align));
}

extern "C" PERFTOOLS_DLL_DECL void tc_deletearray_sized_aligned(void* p, size_t size,
                                                                std::align_val_t align) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNewArray | tcmalloc::kSized | tcmalloc::kAligned>(p, size, static_cast<size_t>(align));
}

extern "C" PERFTOOLS_DLL_DECL void tc_deletearray_aligned_nothrow(void* p, std::align_val_t align,
                                                                  const std::nothrow_t&) PERFTOOLS_NOTHROW {
  free_fast_path<tcmalloc::kKindNewArray | tcmalloc::kAligned>(p, 0, static_cast<size_t>(align));
}

static size_t pagesize = 0;

extern "C" PERFTOOLS_DLL_DECL void* tc_valloc(size_t size) PERFTOOLS_NOTHROW {
  // Allocate page-aligned object of length >= size bytes
  if (pagesize == 0) pagesize = getpagesize();
  return tc_memalign(pagesize, size);
}

extern "C" PERFTOOLS_DLL_DECL void* tc_pvalloc(size_t size) PERFTOOLS_NOTHROW {
  // Round up size to a multiple of pagesize
  if (pagesize == 0) pagesize = getpagesize();
  if (size == 0) {    // pvalloc(0) should allocate one page, according to
    size = pagesize;  // http://man.free4web.biz/man3/libmpatrol.3.html
  }
  size = (size + pagesize - 1) & ~(pagesize - 1);
  return tc_memalign(pagesize, size);
}

extern "C" PERFTOOLS_DLL_DECL void tc_malloc_stats(void) PERFTOOLS_NOTHROW { do_malloc_stats(); }

extern "C" PERFTOOLS_DLL_DECL int tc_mallopt(int cmd, int value) PERFTOOLS_NOTHROW { return do_mallopt(cmd, value); }

#if GPERFTOOLS_HAS_MALLINFO
extern "C" PERFTOOLS_DLL_DECL struct mallinfo tc_mallinfo(void) PERFTOOLS_NOTHROW {
  return do_mallinfo<struct mallinfo>();
}
#endif

#if GPERFTOOLS_HAS_MALLINFO2
extern "C" PERFTOOLS_DLL_DECL struct mallinfo2 tc_mallinfo2(void) PERFTOOLS_NOTHROW {
  return do_mallinfo<struct mallinfo2>();
}
#endif

extern "C" PERFTOOLS_DLL_DECL size_t tc_malloc_size(void* ptr) PERFTOOLS_NOTHROW {
  return MallocExtension::instance()->GetAllocatedSize(ptr);
}

// tc_malloc_skip_new_handler is defined to behave like malloc(), but
// its OOM handling ignores the setting of tc_new_mode. That is OOM
// always return nullptr and sets ENOMEM, no matter tc_set_new_mode().
extern "C" PERFTOOLS_DLL_DECL void* tc_malloc_skip_new_handler(size_t size) PERFTOOLS_NOTHROW {
  return malloc_fast_path<kMallocOOMSkipNewHandler, tcmalloc::kKindMalloc>(size);
}

