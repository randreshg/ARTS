/* SPDX-License-Identifier: Apache-2.0
 *
 * The cut record's counters (cut.h).  An answer takes its unit with
 * arts_edt_queue_unit or arts_edt_queue_cts_unit.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "arts/coherence/cut.h"

void arts_cut_open(struct arts_cut_s *cut, enum arts_cut_site_e site) {
  atomic_init(&cut->due, 1u);
  atomic_init(&cut->cts, 0u);
  atomic_init(&cut->done, (uint8_t)0);
  cut->site = (uint8_t)site;
  cut->edge = false;
  cut->hand_back = (uint8_t)ARTS_CUT_HAND_BACK_NONE;
  cut->landing.addr = 0;
  cut->landing.key = 0;
  cut->landing.txid = 0;
  cut->landing.cookie = 0;
  cut->q.held.pin = NULL;
  cut->q.held.source = NULL;
}

void arts_cut_charge(struct arts_cut_s *cut, uint32_t n) {
  (void)atomic_fetch_add_explicit(&cut->due, n, memory_order_relaxed);
}

bool arts_cut_frame_drop(struct arts_cut_s *cut) {
  uint32_t was = atomic_fetch_sub_explicit(&cut->due, 1u, memory_order_acq_rel);
  assert(was != 0u && "the frame drops its own unit once");
  return was == 1u;
}

void arts_cut_cts_charge(struct arts_cut_s *cut) {
  (void)atomic_fetch_add_explicit(&cut->cts, 2u, memory_order_relaxed);
}

bool arts_cut_cts_frame_drop(struct arts_cut_s *cut) {
  uint32_t was = atomic_fetch_sub_explicit(&cut->cts, 1u, memory_order_acq_rel);
  assert(was != 0u && "the frame drops its own CTS unit once");
  return was == 1u;
}

void arts_cut_close(struct arts_cut_s *cut) {
  atomic_store_explicit(&cut->done, (uint8_t)1, memory_order_release);
}
