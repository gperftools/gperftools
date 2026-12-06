/* -*- Mode: C++; c-basic-offset: 2; indent-tabs-mode: nil -*-
 * Copyright (c) 2026, gperftools Contributors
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
#ifndef TCMALLOC_BASE_GETENV_H_
#define TCMALLOC_BASE_GETENV_H_

#include <config.h>

#include "base/basictypes.h"

// This module is the single place through which gperftools reads its
// configuration from the process environment.
//
// Overriding what gperftools sees
// -------------------------------
// On ELF-based systems and macOS (i.e. not Windows) the main program
// may define
//
//   extern "C" __attribute__((visibility("default"), used))
//   char* tcmalloc_getenv_override(const char* name) { ... }
//
// Both attributes matter. Without default visibility, the definition
// is hidden from shared libtcmalloc/libprofiler whenever the program
// is compiled with -fvisibility=hidden (as gperftools' own tests
// are). Without "used", macOS' -dead_strip silently drops it. In
// either case gperftools just doesn't see the override.
//
// gperftools has a weak default definition of this function, which
// the program's definition replaces. When replaced, gperftools calls
// it for every environment variable lookup and uses its result
// instead of the real process environment (nullptr means "variable
// is not set"). This fully overrides what gperftools "sees". It also
// bypasses the secure-execution check described below, so setuid
// programs can use it to deliberately configure gperftools.
//
// Returned strings must stay valid for the rest of the process
// lifetime. The function may be called very early (e.g. before
// main() and from inside malloc), so it must not allocate memory,
// take locks that malloc might hold, or otherwise call back into
// malloc.
//
// Secure execution
// ----------------
// Absent the override, environment variables are ignored (every
// lookup returns nullptr) when the program runs in "secure
// execution" mode, i.e. setuid/setgid/file-capabilities (AT_SECURE
// on Linux, issetugid() on BSDs and macOS, uid/gid mismatch
// elsewhere). Not applicable on Windows.

namespace tcmalloc {

// Returns value of environment variable name or nullptr if it is not
// set (or hidden by the rules above).
//
// This function is safe to call before C runtime is initialized and
// from malloc-related contexts. On Windows it uses
// GetEnvironmentVariableW() (and does trivial utf16-to-ascii
// conversion; values with non-ascii chars are treated as unset) and
// returns pointer to a static, thread-hostile buffer, so subsequent
// calls invalidate previously returned values. Elsewhere it just uses
// getenv().
ATTRIBUTE_VISIBILITY_HIDDEN const char* GetEnv(const char* name);

}  // namespace tcmalloc

#endif  // TCMALLOC_BASE_GETENV_H_
