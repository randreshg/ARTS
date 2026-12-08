/* SPDX-License-Identifier: Apache-2.0
 *
 * The cut record's counters and the post of its semaphore (cut.h).  A unit
 * here only posts, on a record its frame sleeps on; a queued record's answers
 * take their units with arts_edt_queue_unit and arts_edt_queue_cts_unit,
 * and its semaphore is never initialised, posted or destroyed.
 */

#include <assert.h>
#include <semaphore.h>
#include <stdbool.h>
#include <stdint.h>

#include "arts/coherence/cut.h"

void arts_cut_open(struct arts_cut_s *cut, enum arts_cut_site_e site,
                   bool queued) {
  atomic_init(&cut->due, 1u);
  atomic_init(&cut->cts, 0u);
  atomic_init(&cut->done, (uint8_t)0);
  cut->site = (uint8_t)site;
  cut->queued = queued ? 1 : 0;
  cut->edge = false;
  cut->hand_back = (uint8_t)ARTS_CUT_HAND_BACK_NONE;
  cut->landing.addr = 0;
  cut->landing.key = 0;
  cut->landing.txid = 0;
  cut->landing.cookie = 0;
  if (queued) {
    cut->q.held.pin = NULL;
    cut->q.held.source = NULL;
  } else {
    cut->name = 0;
    sem_init(&cut->sem, 0, 0);
  }
}

void arts_cut_charge(struct arts_cut_s *cut, uint32_t n) {
  (void)atomic_fetch_add_explicit(&cut->due, n, memory_order_relaxed);
}

bool arts_cut_unit(struct arts_cut_s *cut) {
  /* This unit, not yet taken, keeps due above zero, so the record is open;
   * `queued` was written before the record was exposed to any answer. */
  assert(!cut->queued && "a queued record's unit is arts_edt_queue_unit");
  uint32_t was = atomic_fetch_sub_explicit(&cut->due, 1u, memory_order_acq_rel);
  assert(was != 0u && "an answer's unit was charged before it could exist");
  if (was != 1u) {
    return false;
  }
  sem_post(&cut->sem);
  return true;
}

bool arts_cut_frame_drop(struct arts_cut_s *cut) {
  uint32_t was = atomic_fetch_sub_explicit(&cut->due, 1u, memory_order_acq_rel);
  assert(was != 0u && "the frame drops its own unit once");
  return was == 1u;
}

void arts_cut_cts_charge(struct arts_cut_s *cut) {
  (void)atomic_fetch_add_explicit(&cut->cts, 2u, memory_order_relaxed);
}

bool arts_cut_cts_unit(struct arts_cut_s *cut) {
  /* This unit, not yet taken, keeps the CTS counter above zero, and the
   * frame's unit on due keeps the record open; `queued` was written before
   * the record was exposed to any answer. */
  assert(!cut->queued &&
         "a queued record's CTS unit is arts_edt_queue_cts_unit");
  uint32_t was = atomic_fetch_sub_explicit(&cut->cts, 1u, memory_order_acq_rel);
  assert(was != 0u && "a CTS's unit was charged before it could exist");
  if (was != 1u) {
    return false;
  }
  sem_post(&cut->sem);
  return true;
}

bool arts_cut_cts_frame_drop(struct arts_cut_s *cut) {
  uint32_t was = atomic_fetch_sub_explicit(&cut->cts, 1u, memory_order_acq_rel);
  assert(was != 0u && "the frame drops its own CTS unit once");
  return was == 1u;
}

void arts_cut_close(struct arts_cut_s *cut) {
  bool sleeps = cut->queued == 0;
  atomic_store_explicit(&cut->done, (uint8_t)1, memory_order_release);
  if (sleeps) {
    sem_destroy(&cut->sem);
  }
}
