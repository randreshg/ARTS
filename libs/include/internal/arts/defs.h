/******************************************************************************
** This material was prepared as an account of work sponsored by an agency   **
** of the United States Government.  Neither the United States Government    **
** nor the United States Department of Energy, nor Battelle, nor any of      **
** their employees, nor any jurisdiction or organization that has cooperated **
** in the development of these materials, makes any warranty, express or     **
** implied, or assumes any legal liability or responsibility for the accuracy,*
** completeness, or usefulness or any information, apparatus, product,       **
** software, or process disclosed, or represents that its use would not      **
** infringe privately owned rights.                                          **
**                                                                           **
** Reference herein to any specific commercial product, process, or service  **
** by trade name, trademark, manufacturer, or otherwise does not necessarily **
** constitute or imply its endorsement, recommendation, or favoring by the   **
** United States Government or any agency thereof, or Battelle Memorial      **
** Institute. The views and opinions of authors expressed herein do not      **
** necessarily state or reflect those of the United States Government or     **
** any agency thereof.                                                       **
**                                                                           **
**                      PACIFIC NORTHWEST NATIONAL LABORATORY                **
**                                  operated by                              **
**                                    BATTELLE                               **
**                                     for the                               **
**                      UNITED STATES DEPARTMENT OF ENERGY                   **
**                         under Contract DE-AC05-76RL01830                  **
**                                                                           **
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
** you may not use this file except in compliance with the License.          **
** You may obtain a copy of the License at                                   **
**                                                                           **
**    https://www.apache.org/licenses/LICENSE-2.0                            **
**                                                                           **
** Unless required by applicable law or agreed to in writing, software       **
** distributed under the License is distributed on an "AS IS" BASIS, WITHOUT **
** WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the  **
** License for the specific language governing permissions and limitations   **
******************************************************************************/
#ifndef ARTS_DEFS_H
#define ARTS_DEFS_H

/**
 * @file defs.h
 * @brief Compiler attribute abstraction layer for GCC/Clang.
 *
 * ARTS targets strict @c -std=c17 (@c CMAKE_C_EXTENSIONS=OFF).
 * Double-underscore attribute spellings (@c __packed__, @c __weak__, …)
 * are silently accepted by GCC/Clang under @c -std=c17 without needing
 * @c __extension__.  These wrapper macros allow attributes to appear in
 * any position (before declarations, between @c struct and tag name,
 * after parameter lists, etc.).
 */

#if !defined(__GNUC__) && !defined(__clang__)
#error "ARTS requires GCC or Clang."
#endif

/** Generic attribute wrapper — passes @p x to @c __attribute__. */
#define ARTS_ATTRIBUTE(x) __attribute__((x))

/** Structure packing — place between @c struct and the tag name.
 *  @code struct ARTS_PACKED foo { ... }; @endcode */
#define ARTS_PACKED ARTS_ATTRIBUTE(__packed__)

/** Weak symbol — backs @c ARTS_WEAK_IMPORT. */
#define ARTS_WEAK ARTS_ATTRIBUTE(__weak__)

/** Weak-import attribute — uses @c __weak_import__ on macOS, @c __weak__
 * elsewhere. */
#ifdef __APPLE__
#define ARTS_WEAK_IMPORT ARTS_ATTRIBUTE(__weak_import__)
#else
#define ARTS_WEAK_IMPORT ARTS_WEAK
#endif

/** Pure function — return value depends only on arguments and global state.
 *  Enables additional compiler optimizations for idempotent functions. */
#define ARTS_PURE ARTS_ATTRIBUTE(__pure__)

/** Inlining at every call site, for a protocol word's state-transition
 *  arbiter and the step that commits it, and for a release's write half that
 *  two entry points share.  The contract: every runtime call passes the
 *  operation as a constant, so the inlined arbiter compiles to that
 *  operation's case alone inside the site's CAS loop; and a write half is
 *  called with any release-only step as a constant, so each entry point
 *  compiles to its own statements alone.  An optimized build forces it,
 *  whatever a caller's size, since left to the inlining heuristics a site
 *  could keep a call, a dispatch on the operation and a decode of every
 *  field in each attempt.  Without optimization nothing folds and forcing
 *  only grows every caller's frame and text, so such a build calls it as an
 *  ordinary static function. */
#ifdef __OPTIMIZE__
#define ARTS_ALWAYS_INLINE inline ARTS_ATTRIBUTE(__always_inline__)
#else
#define ARTS_ALWAYS_INLINE inline
#endif

/** Custom alignment — wraps @c __attribute__((aligned(n))).
 *  @param n Required alignment in bytes (must be a power of two). */
#define ARTS_ALIGNED(n) ARTS_ATTRIBUTE(__aligned__(n))

/** Cache-line size — the granularity of false-sharing isolation. */
#define ARTS_CACHE_LINE_SIZE 64

/** Alignment for shared (multi-thread-accessed) objects.  Each such object is
 *  pinned to a full cache line so independent shared objects never sit on the
 *  same line (false-sharing isolation) and per-object atomics own their line.
 *  NOTE: bare @c __attribute__((aligned)) resolves to max_align_t (only 16B on
 *  x86-64) — too small to isolate cache lines — so this is pinned to the
 *  cache-line size.  Every allocation of an ARTS_ALIGNED_MAX object MUST pass
 *  @c ARTS_CACHE_LINE_SIZE to @c arts_malloc_aligned / @c arts_calloc_aligned. */
#define ARTS_ALIGNED_MAX ARTS_ALIGNED(ARTS_CACHE_LINE_SIZE)

/** Branch prediction hint — indicates the condition is likely true. */
#define ARTS_LIKELY(x) __extension__ __builtin_expect(!!(x), 1)

/** Branch prediction hint — indicates the condition is likely false. */
#define ARTS_UNLIKELY(x) __extension__ __builtin_expect(!!(x), 0)

/** Thread-local storage — C11 @c _Thread_local in C, C++11 @c thread_local
 *  in C++/CUDA.  Replaces the non-standard @c __thread throughout ARTS. */
#ifdef __cplusplus
#define ARTS_THREAD_LOCAL thread_local
#else
#define ARTS_THREAD_LOCAL _Thread_local
#endif

/* Thread-local storage a fault's signal handler reads: the initial-exec model
 * reaches it without a call that may allocate.  libarts is linked into the
 * program, never dlopen'd, so its thread-local block is static and the model
 * always applies.  Every declaration and the definition carry it; nvcc does
 * not take the attribute, so a CUDA unit reaches these through the default
 * model while the C definitions keep initial-exec. */
#ifdef __CUDACC__
#define ARTS_THREAD_LOCAL_IE ARTS_THREAD_LOCAL
#else
#define ARTS_THREAD_LOCAL_IE                                                   \
  __attribute__((tls_model("initial-exec"))) ARTS_THREAD_LOCAL
#endif

/** 128-bit unsigned integer type (used for 128-bit CAS in lock-free queues).
 *  Withheld from CUDA units, which compile no user of it; nvcc compiles
 *  unsigned __int128 in host code. */
#ifndef __CUDACC__
__extension__ typedef unsigned __int128 arts_uint128_t;
#endif

#endif /* ARTS_DEFS_H */
