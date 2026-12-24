/* SPDX-License-Identifier: Apache-2.0 */

#ifndef ARTS_TESTS_REGPOOL_COUNTED_H
#define ARTS_TESTS_REGPOOL_COUNTED_H

/* The registered pool's source, compiled into the including test with its
 * counting sites recorded per node, whatever counters the tree compiles in:
 *   pool_cascades(node)    allocations of threads on `node` that left the fast
 *                          path (NUM_POOL_CASCADE's events);
 *   pool_spills(node)      those among them another node's arena served
 *                          (NUM_POOL_SPILL's);
 *   pool_node_fulls()      grows that read a node with no room for a slab
 *                          (NUM_POOL_NODE_FULL's events);
 *   pool_mapped(),
 *   pool_mapped_outside()  the bytes BYTES_POOL_MAPPED and
 *                          BYTES_POOL_MAPPED_OUTSIDE hold;
 *   pool_moved(),
 *   pool_stray()           the bytes BYTES_POOL_MOVED and BYTES_POOL_STRAY
 *                          hold;
 *   pool_refused_binds()   binds that found an arena with no room for the
 *                          thread's part of its heap.
 * pool_counts_reset() sets all to 0.
 *
 * It defines what the pool's log and fatal paths and its per-thread tables
 * reference, so it goes into one translation unit of a program that links the
 * allocator and the fabric library but neither the runtime nor the pool's
 * object.  A test that defines REGPOOL_COUNTED_OWN_EXIT or
 * REGPOOL_COUNTED_OWN_CALLOC defines arts_exit or arts_calloc. */

#include <stdio.h>
#include <unistd.h>

#include <mimalloc.h>

#include "arts/counter/Preamble.h"
#include "arts/memory/regpool.h"
#include "arts/runtime_state.h"
#include "arts/system/identity.h"
#include "arts/system/shutdown.h"

unsigned int arts_global_rank_id = 0;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
#ifndef REGPOOL_COUNTED_OWN_CALLOC
void *arts_calloc(size_t nmemb, size_t size) { return mi_calloc(nmemb, size); }
#endif
void arts_free(void *ptr) { mi_free(ptr); }

#define FATAL_STATUS 3
#ifndef REGPOOL_COUNTED_OWN_EXIT
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  (void)rc;
  fflush(NULL);
  _exit(FATAL_STATUS);
}
#endif

#define POOL_COUNTED_NODES 64
static _Atomic(unsigned) g_pool_cascades[POOL_COUNTED_NODES];
static _Atomic(unsigned) g_pool_spills[POOL_COUNTED_NODES];
static _Atomic(unsigned) g_pool_refused_binds;
static _Atomic(unsigned) g_pool_node_fulls;
static _Atomic(uint64_t) g_pool_mapped;
static _Atomic(uint64_t) g_pool_mapped_outside;
static _Atomic(uint64_t) g_pool_moved;
static _Atomic(uint64_t) g_pool_stray;

/* Both sites have the asking thread's node in scope. */
#undef INCREMENT_NUM_POOL_CASCADE_BY
#define INCREMENT_NUM_POOL_CASCADE_BY(v)                                       \
  atomic_fetch_add_explicit(&g_pool_cascades[node], (v), memory_order_relaxed)
#undef INCREMENT_NUM_POOL_SPILL_BY
#define INCREMENT_NUM_POOL_SPILL_BY(v)                                         \
  atomic_fetch_add_explicit(&g_pool_spills[node], (v), memory_order_relaxed)
#undef INCREMENT_NUM_POOL_NODE_FULL_BY
#define INCREMENT_NUM_POOL_NODE_FULL_BY(v)                                     \
  atomic_fetch_add_explicit(&g_pool_node_fulls, (v), memory_order_relaxed)
#undef INCREMENT_BYTES_POOL_MAPPED_BY
#define INCREMENT_BYTES_POOL_MAPPED_BY(v)                                      \
  atomic_fetch_add_explicit(&g_pool_mapped, (v), memory_order_relaxed)
#undef DECREMENT_BYTES_POOL_MAPPED_BY
#define DECREMENT_BYTES_POOL_MAPPED_BY(v)                                      \
  atomic_fetch_sub_explicit(&g_pool_mapped, (v), memory_order_relaxed)
#undef INCREMENT_BYTES_POOL_MAPPED_OUTSIDE_BY
#define INCREMENT_BYTES_POOL_MAPPED_OUTSIDE_BY(v)                              \
  atomic_fetch_add_explicit(&g_pool_mapped_outside, (v), memory_order_relaxed)
#undef DECREMENT_BYTES_POOL_MAPPED_OUTSIDE_BY
#define DECREMENT_BYTES_POOL_MAPPED_OUTSIDE_BY(v)                              \
  atomic_fetch_sub_explicit(&g_pool_mapped_outside, (v), memory_order_relaxed)

#undef INCREMENT_BYTES_POOL_MOVED_BY
#define INCREMENT_BYTES_POOL_MOVED_BY(v)                                       \
  atomic_fetch_add_explicit(&g_pool_moved, (v), memory_order_relaxed)
#undef INCREMENT_BYTES_POOL_STRAY_BY
#define INCREMENT_BYTES_POOL_STRAY_BY(v)                                       \
  atomic_fetch_add_explicit(&g_pool_stray, (v), memory_order_relaxed)

/* A bind makes the thread's part of the heap inside its window, which reads
 * other than open afterwards when the arena had no room. */
static void pool_make_theap(mi_heap_t *h, const uint8_t *window, uint8_t open) {
  (void)mi_heap_theap(h);
  if (*window != open)
    atomic_fetch_add_explicit(&g_pool_refused_binds, 1, memory_order_relaxed);
}
#define mi_heap_theap(h)                                                       \
  pool_make_theap((h), &t_theap_window, REGPOOL_WINDOW_OPEN)

#include "../../libs/src/core/memory/regpool.c"

static inline unsigned pool_cascades(int node) {
  return atomic_load_explicit(&g_pool_cascades[node], memory_order_relaxed);
}
static inline unsigned pool_spills(int node) {
  return atomic_load_explicit(&g_pool_spills[node], memory_order_relaxed);
}
static inline unsigned pool_refused_binds(void) {
  return atomic_load_explicit(&g_pool_refused_binds, memory_order_relaxed);
}
static inline unsigned pool_node_fulls(void) {
  return atomic_load_explicit(&g_pool_node_fulls, memory_order_relaxed);
}
static inline uint64_t pool_mapped(void) {
  return atomic_load_explicit(&g_pool_mapped, memory_order_relaxed);
}
static inline uint64_t pool_mapped_outside(void) {
  return atomic_load_explicit(&g_pool_mapped_outside, memory_order_relaxed);
}
static inline uint64_t pool_moved(void) {
  return atomic_load_explicit(&g_pool_moved, memory_order_relaxed);
}
static inline uint64_t pool_stray(void) {
  return atomic_load_explicit(&g_pool_stray, memory_order_relaxed);
}
static inline void pool_counts_reset(void) {
  for (int n = 0; n < POOL_COUNTED_NODES; n++) {
    atomic_store_explicit(&g_pool_cascades[n], 0, memory_order_relaxed);
    atomic_store_explicit(&g_pool_spills[n], 0, memory_order_relaxed);
  }
  atomic_store_explicit(&g_pool_refused_binds, 0, memory_order_relaxed);
  atomic_store_explicit(&g_pool_node_fulls, 0, memory_order_relaxed);
  atomic_store_explicit(&g_pool_mapped, 0, memory_order_relaxed);
  atomic_store_explicit(&g_pool_mapped_outside, 0, memory_order_relaxed);
  atomic_store_explicit(&g_pool_moved, 0, memory_order_relaxed);
  atomic_store_explicit(&g_pool_stray, 0, memory_order_relaxed);
}

#endif /* ARTS_TESTS_REGPOOL_COUNTED_H */
