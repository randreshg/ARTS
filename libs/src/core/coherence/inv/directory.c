/* SPDX-License-Identifier: Apache-2.0
 *
 * INV protocol shared home-side infrastructure.
 *
 * Defines: arts_db_home_init, arts_db_home_teardown.
 *
 * The home's destroy (arts_db_destroy_arrived, behind the common
 * arts_handler_db_destroy) lives in engine.c: it fans out over the wire, and
 * this TU must stay linkable standalone (pure lifecycle) for the whitebox
 * unit tests.
 *
 * This TU carries the home-directory lifecycle shared by both read-source
 * variants.  The arbiters live in arbiters.c, and the handler/sender bodies
 * live in the read-source TU (home.c or owner.c) plus the shared engine.c.
 * The home request FIFO is grantreq_queue.c.
 *
 * Compiled only for ARTS_VALIDITY=INV.
 */

#include "arts/coherence/inv/types.h"

#include "arts/utils/stdatomic_compat.h"
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>

#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/utils/malloc.h"

/* ===== Home-directory lifecycle ========================================= */

void arts_db_home_init(struct arts_db_s *db, unsigned int rw_holder,
                       unsigned int nranks) {
  /* Grant plane: the creator boots holding it (arts_db_create defaults to an
   * RW acquire under the OCR contract).  No count here: ownership lives on
   * the holder's writer_count, and a revoking home also names the holder
   * now, at number 0; a home whose grants come back unasked names none. */
#ifndef ARTS_RETENTION_PURGE
  atomic_store_explicit(&db->rw_holder, arts_db_holder_word(rw_holder, 0u),
                        memory_order_relaxed);
#endif
  arts_home_grantreq_queue_init(&db->pending_rw);
  atomic_store_explicit(&db->grant_baton, 0u, memory_order_relaxed);
#ifndef ARTS_RETENTION_PURGE
  atomic_store_explicit(&db->pending_install_owner, 0u, memory_order_relaxed);
  atomic_store_explicit(&db->kept_order, (struct arts_db_kept_order_s *)NULL,
                        memory_order_relaxed);
#endif
#ifdef ARTS_RETENTION_PURGE
  atomic_store_explicit(&db->pending_return_from, ARTS_GRANT_NO_RETURNER,
                        memory_order_relaxed);
#endif

#ifdef ARTS_READ_SOURCE_HOME
  /* Round plane: no round held, no ack outstanding. */
  struct arts_db_inv_round_s *round = &db->round;
  atomic_store_explicit(&round->round_queue, (uintptr_t)0,
                        memory_order_relaxed);
  atomic_store_explicit(&round->round_acks, 0u, memory_order_relaxed);
  atomic_store_explicit(&db->hver, 1u, memory_order_relaxed);
  round->round_entries = NULL;
  arts_rank_bitset_init(&db->roster, nranks);
  assert(db->roster.nwords <= INV_ROUND_MAX_WORDS &&
         "a round keeps one target mask per roster word on its stack");
#else
  /* No read held: the round and its list are every rank's cache's. */
  arts_lf_stack_init(&db->bounced);
#endif
  arts_rank_bitset_init(&db->cached_ranks, nranks);
  /* A creator on another rank holds a cache of the block from the moment it
   * made it, so the destroy must reach that rank too: its cache would
   * otherwise outlive the block, keeping its storage and the rank's route
   * slot for the GUID. */
  if (rw_holder < nranks) {
    (void)arts_rank_bitset_set(&db->cached_ranks, rw_holder);
  }
}

void arts_db_home_teardown(struct arts_db_s *db) {
  if (db == NULL) {
    return;
  }
  arts_home_grantreq_queue_destroy(&db->pending_rw);
#ifndef ARTS_RETENTION_PURGE
  /* Outside the destroy contract an order can still be kept here.  Relaxed:
   * the descriptor's last-reference decrement orders this after every
   * access. */
  arts_free(atomic_load_explicit(&db->kept_order, memory_order_relaxed));
#endif
#ifdef ARTS_READ_SOURCE_OWNER
  /* Free the reads still held.  Under the destroy contract none is (the
   * destroy round ends with the list empty); outside it a shutdown can cut
   * the CONFIRM a held read waits for.  Relaxed: the descriptor's
   * last-reference decrement orders this after every pusher, each of which
   * pushed under a reference it released after. */
  arts_lf_link_t *n =
      atomic_exchange_explicit(&db->bounced.head, NULL, memory_order_relaxed);
  while (n != NULL) {
    arts_lf_link_t *nx = atomic_load_explicit(&n->next, memory_order_relaxed);
    arts_free(n);
    n = nx;
  }
#else
  /* Free the releases still queued and the batch of a round that never
   * finished.  Under the destroy contract both are empty.  Outside it the
   * round can be held here, unarmed with its batch, when its last ack found
   * the home retired and dropped the round's count instead of finishing it,
   * or still armed, when the teardown sweep dropped that count after a
   * shutdown cut its acks.  Relaxed: the descriptor's last-reference
   * decrement orders this after every pusher, each of which pushed under a
   * reference it released after. */
  struct arts_db_inv_round_s *round = &db->round;
  struct arts_db_inv_entry_s *e =
      (struct arts_db_inv_entry_s *)(atomic_exchange_explicit(
                                         &round->round_queue, (uintptr_t)0,
                                         memory_order_relaxed) &
                                     ~INV_ROUND_OPEN);
  while (e != NULL) {
    struct arts_db_inv_entry_s *nx = e->next;
    arts_free(e);
    e = nx;
  }
  for (e = round->round_entries; e != NULL;) {
    struct arts_db_inv_entry_s *nx = e->next;
    arts_free(e);
    e = nx;
  }
  round->round_entries = NULL;
  arts_rank_bitset_destroy(&db->roster);
#endif
  arts_rank_bitset_destroy(&db->cached_ranks);
}
