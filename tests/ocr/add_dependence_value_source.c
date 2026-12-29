/* SPDX-License-Identifier: Apache-2.0
 *
 * A source of arts_add_dependence whose lowest bit is clear is no event: it is
 * delivered to the destination as a value, whatever its other bits, with no
 * data block behind it.  Each value (42, and 2^63, whose top bits no rank
 * field could hold) goes to
 *   - an EDT's slot in DB_MODE_SCALAR, the EDT homed on the calling rank and,
 *     with peers, on the last rank;
 *   - an event, homed on the calling rank and, with peers, on the next, whose
 *     dependent EDT (on the last rank) reads it.
 * The dependent must see the value unchanged, in DB_MODE_SCALAR, with no
 * pointer.  Every dependent is a member of one group, so the finale runs only
 * once each was satisfied.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>

#define VALUES 2u
#define MAX_EVENTS (VALUES * 2u)

static arts_guid_t value_of(unsigned int v) {
  return v == 0u ? (arts_guid_t)42 : (arts_guid_t)((uint64_t)1 << 63);
}

static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (depv[0].guid != (arts_guid_t)paramv[0] || depv[0].ptr != NULL ||
      depv[0].mode != DB_MODE_SCALAR) {
    arts_printf("FAIL: add_dependence_value_source: slot 0 holds %lu ptr %p "
                "mode %u, want %lu with no pointer and mode %u\n",
                (unsigned long)depv[0].guid, depv[0].ptr,
                (unsigned)depv[0].mode, (unsigned long)paramv[0],
                (unsigned)DB_MODE_SCALAR);
    arts_test_fail();
  }
}

static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  for (uint32_t i = 0; i < paramc; i++) {
    arts_event_destroy((arts_guid_t)paramv[i]);
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: add_dependence_value_source\n");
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
  unsigned int self = arts_get_current_rank();
  unsigned int last = ranks - 1u;
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);
  uint64_t events[MAX_EVENTS];
  uint32_t event_count = 0;

  for (unsigned int v = 0; v < VALUES; v++) {
    uint64_t cv[1] = {(uint64_t)value_of(v)};
    unsigned int homes[2] = {self, last};
    for (unsigned int h = 0; h < (last == self ? 1u : 2u); h++) {
      arts_guid_t sink =
          arts_edt_create(checker, 1, cv, 1, NULL,
                          &(arts_edt_hint_t){.rank = homes[h],
                                             .group = group,
                                             .worker = ARTS_HINT_ANY_WORKER});
      arts_add_dependence(value_of(v), sink, 0, DB_MODE_SCALAR);
    }
    arts_event_hint_t eh = ARTS_EVENT_HINT_DEFAULTS;
    eh.rank = (self + 1u) % ranks;
    arts_guid_t event = arts_event_create(&eh);
    arts_guid_t reader = arts_edt_create(
        checker, 1, cv, 1, NULL,
        &(arts_edt_hint_t){
            .rank = last, .group = group, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(event, reader, 0, DB_MODE_SCALAR);
    arts_add_dependence(value_of(v), event, ARTS_EVENT_LATCH_DECR_SLOT,
                        DB_MODE_NULL);
    events[event_count++] = (uint64_t)event;
  }

  arts_guid_t f = arts_edt_create(
      finale, event_count, events, 1, NULL,
      &(arts_edt_hint_t){.rank = self, .worker = ARTS_HINT_ANY_WORKER});
  arts_event_add_dependence_to_edt(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
