/* SPDX-License-Identifier: Apache-2.0
 *
 * The grant's cache-side RW waiter queue.
 *
 * A Treiber stack of parked write acquires.  Order is immaterial — every
 * waiter a take moves out is woken, so there is nothing to be fair about —
 * which is why a LIFO push/drain-all suffices here while the home's request
 * FIFO (drain-one, and therefore order-bearing) stays Vyukov.
 *
 * Kept in its own translation unit so it can be linked, and unit-tested,
 * without dragging in the rest of the grant plane.
 */
#include "arts/coherence/types.h"
#include "arts/utils/lockfree_lifo.h"
#include "arts/utils/malloc.h"

/*--- per-cache pending_rw stack (Treiber) -------------------------------
 *
 * The per-cache RW waiter chain.  A Treiber stack (arts_lf_stack_t): each
 * waiter embeds an arts_lf_link_t as its first member.
 *
 * Concurrency model:
 *   Producers — this rank's acquiring threads (arts_db_acquire_remote_rw on a
 *               worker or a progress thread), any number at once; push
 *               prepends to the head with an acq_rel CAS.
 *   Consumers — each take moves the whole chain out with one atomic
 *               exchange: a grant's drain (arts_db_grant_take_waiters, then
 *               arts_db_drain_pending_rw_after_grant, or under PURGE
 *               arts_db_grant_commit_drain), the merge of that drain's
 *               re-arm (arts_db_grant_rearm), and the write axis's winner
 *               that finds this rank holding the grant
 *               (arts_db_acquire_remote_rw).  The drain, with its re-arm's
 *               merges, and the winner each count what they took and add
 *               the waiters' holds before waking any.  The three
 *               exclude each other by the rank's write axis: a drain takes
 *               only while the axis is SENT (its grant answers that request,
 *               and it clears the axis after its take), the other two only
 *               while they hold it OPEN.  Teardown destroys what is left.
 *
 * Memory: heap-allocated waiters (one malloc per producer).  chain_wake /
 * destroy free each waiter (chain_wake after its callback).  The consume order
 * is LIFO and immaterial — every waiter is woken regardless of order — which is
 * why a stack suffices here while the home grantreq queue (drain-one) stays
 * Vyukov. */

void arts_pending_rw_queue_init(arts_lf_stack_t *q) { arts_lf_stack_init(q); }

void arts_pending_rw_queue_push(arts_lf_stack_t *q,
                                struct arts_db_rw_waiter_s *w) {
  arts_lf_stack_push(q, &w->link);
}

arts_lf_link_t *arts_pending_rw_queue_take(arts_lf_stack_t *q) {
  /* Detach the whole chain without consuming it, so a caller that must know
   * how many waiters it has BEFORE waking any of them can walk it twice.  Same
   * exchange, and the same guarantee: a producer prepending concurrently forms
   * a fresh stack for the next take, so no waiter is lost. */
  return arts_lf_stack_drain(q);
}

/* A snapshot that is never dereferenced, so relaxed: what orders it is the
 * caller's.  The first check after a won claim sees the last take because the
 * claim CAS acquires the release of the clear that followed it; the re-checks
 * after the coalescing flag's give-back and take (arts_db_acquire_remote_rw,
 * arts_db_grant_take_waiters) follow a seq_cst fence that pairs with the
 * pusher's. */
bool arts_pending_rw_queue_pending(arts_lf_stack_t *q) {
  return atomic_load_explicit(&q->head, memory_order_relaxed) != NULL;
}

unsigned int arts_pending_rw_chain_count(arts_lf_link_t *chain) {
  unsigned int n = 0u;
  for (arts_lf_link_t *c = chain; c != NULL;
       c = atomic_load_explicit(&c->next, memory_order_relaxed)) {
    n++;
  }
  return n;
}

void arts_pending_rw_chain_wake(arts_lf_link_t *chain,
                                void (*cb)(const struct arts_db_rw_waiter_s *w,
                                           void *ctx),
                                void *ctx) {
  while (chain != NULL) {
    arts_lf_link_t *next =
        atomic_load_explicit(&chain->next, memory_order_relaxed);
    struct arts_db_rw_waiter_s *w =
        ARTS_CONTAINER_OF(chain, struct arts_db_rw_waiter_s, link);
    uint8_t census = arts_db_census_serving_waiter(ARTS_DB_CENSUS_HELD(w));
    cb(w, ctx);
    arts_db_census_served(census);
    arts_free(w);
    chain = next;
  }
}

void arts_pending_rw_queue_destroy(arts_lf_stack_t *q) {
  /* Single-threaded at destroy: drain the chain and free every waiter. */
  arts_lf_link_t *node = arts_lf_stack_drain(q);
  while (node != NULL) {
    arts_lf_link_t *next =
        atomic_load_explicit(&node->next, memory_order_relaxed);
    arts_free(ARTS_CONTAINER_OF(node, struct arts_db_rw_waiter_s, link));
    node = next;
  }
}
