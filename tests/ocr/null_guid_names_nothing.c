/* SPDX-License-Identifier: Apache-2.0
 *
 * NULL_GUID names no EDT and no event, so no entry that takes an EDT's or an
 * event's GUID acts on it, sends it anywhere or parks anything for it:
 *   EDT entries    arts_edt_destroy, arts_edt_satisfy_slot;
 *   event entries  arts_event_destroy, arts_event_satisfy,
 *                  arts_event_satisfy_slot (both latch slots).
 * One EDT on every rank calls each of them with NULL_GUID as the object, and
 * then decrements a latch homed on rank 0; the EDT that the latch's fire
 * makes runnable holds no data block, prints the pass line and ends the run.
 * A call that routed NULL_GUID would reach the transport, which refuses a rank
 * that is none of the run's, or leave a message parked on a slot no object
 * ever fills, which the quiescent end's walk reports.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>

static void caller(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_edt_destroy(NULL_GUID);
  arts_edt_satisfy_slot(NULL_GUID, 0, NULL_GUID, DB_MODE_SCALAR);
  arts_event_destroy(NULL_GUID);
  arts_event_satisfy(NULL_GUID, NULL_GUID);
  arts_event_satisfy_slot(NULL_GUID, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(NULL_GUID, NULL_GUID, ARTS_EVENT_LATCH_INCR_SLOT);
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
}

static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: null_guid_names_nothing\n");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int ranks = arts_get_total_ranks();
  arts_event_hint_t lh = ARTS_EVENT_HINT_LATCH((int32_t)ranks);
  lh.auto_destroy = true;
  arts_guid_t latch = arts_event_create(&lh);
  arts_guid_t f = arts_edt_create(
      finale, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_event_add_dependence_to_edt(latch, f, 0, DB_MODE_SCALAR);
  uint64_t pv[1] = {(uint64_t)latch};
  for (unsigned int r = 0; r < ranks; r++) {
    (void)arts_edt_create(
        caller, 1, pv, 0, NULL,
        &(arts_edt_hint_t){.rank = r, .worker = ARTS_HINT_ANY_WORKER});
  }
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
