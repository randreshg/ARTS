/* SPDX-License-Identifier: Apache-2.0
 *
 * arts_gated_mpsc_t — a multi-producer queue any thread may take from, one
 * taker at a time.
 *
 * Any thread pushes.  The taker is whichever thread holds the gate.
 * `pending` counts the nodes pushed and not yet taken.  A taker that reads
 * zero, or loses the gate, or meets a push between its exchange and its link
 * store, takes nothing; a caller that must have the node tries again.
 * Nothing sleeps on the queue, so no reading of `pending` has to be ordered
 * with a push by anything but the retry.
 *
 * Orders:
 *   pending  relaxed; only its own value.  It is raised before the push and
 *            lowered after the pop, so it is never below the number of nodes
 *            queued: a thread that reads zero after its own pushes knows that
 *            every node it pushed was taken.
 *   gate     taken by an acq_rel compare-and-swap from 0, put down by a
 *            release store: the next holder acquires the queue's consumer
 *            side (its plain tail) as the last one left it.
 * A node reaches its taker through the queue's own publication.
 */
#ifndef ARTS_UTILS_GATED_MPSC_H
#define ARTS_UTILS_GATED_MPSC_H
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>

#include "arts/defs.h"
#include "arts/utils/mpsc.h"
#include "arts/utils/stdatomic_compat.h"

typedef struct {
  arts_mpsc_t q;
  _Atomic(unsigned int) pending;
  _Atomic(unsigned int) gate;
} ARTS_ALIGNED(64) arts_gated_mpsc_t;

static inline void arts_gated_mpsc_init(arts_gated_mpsc_t *g) {
  arts_mpsc_init(&g->q);
  atomic_store_explicit(&g->pending, 0u, memory_order_relaxed);
  atomic_store_explicit(&g->gate, 0u, memory_order_relaxed);
}

static inline void arts_gated_mpsc_push(arts_gated_mpsc_t *g,
                                        arts_lf_link_t *n) {
  atomic_fetch_add_explicit(&g->pending, 1u, memory_order_relaxed);
  arts_mpsc_push(&g->q, n);
}

static inline bool arts_gated_mpsc_has(const arts_gated_mpsc_t *g) {
  return atomic_load_explicit(&g->pending, memory_order_relaxed) != 0u;
}

/* The oldest node, or NULL: nothing pending, the gate held by another taker,
 * or the oldest push not linked yet. */
static inline arts_lf_link_t *arts_gated_mpsc_take(arts_gated_mpsc_t *g) {
  if (!arts_gated_mpsc_has(g)) {
    return NULL;
  }
  unsigned int open = 0u;
  if (!atomic_compare_exchange_strong_explicit(
          &g->gate, &open, 1u, memory_order_acq_rel, memory_order_relaxed)) {
    return NULL;
  }
  arts_lf_link_t *n = arts_mpsc_pop(&g->q);
  if (n != NULL) {
    atomic_fetch_sub_explicit(&g->pending, 1u, memory_order_relaxed);
  }
  atomic_store_explicit(&g->gate, 0u, memory_order_release);
  return n;
}

#ifdef __cplusplus
}
#endif
#endif /* ARTS_UTILS_GATED_MPSC_H */
