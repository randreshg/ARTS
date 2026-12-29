/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_create_remote_group_rejected — a create's hint.group must
 * name a group homed on the creating rank: the join INCR is local, and an
 * INCR shipped to another rank's group is not ordered against the new EDT's
 * completion DECR.  arts_edt_create_core raises a fatal error instead of
 * silently shipping such an INCR.
 *
 * Debug-only (the check is an assertion, compiled out of a Release build):
 * rank 0 creates a group homed on itself and hands its GUID to an EDT
 * it places on rank 1.  That EDT, running on rank 1, tries to create a
 * further EDT naming the rank-0 group as hint.group — the mismatch
 * (group home 0 != creating rank 1) raises the error on rank 1 and that
 * process exits 1, the spawner's status, so the test passes when it exits 1
 * and the error text names the guard.
 */
#include <stdint.h>
#include <stdio.h>

#include "arts.h"

#include "../test_failure_status.h"

static void dummy_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

static void prober_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t remote_group = (arts_guid_t)paramv[0];
  /* This call runs on rank 1; remote_group is homed on rank 0, so
   * arts_edt_create_core's remote-group check must reject it. */
  (void)arts_edt_create(dummy_edt, 0, NULL, 0, NULL,
                        &(arts_edt_hint_t){.rank = 1,
                                           .group = remote_group,
                                           .worker = ARTS_HINT_ANY_WORKER});
  /* Unreached if the check fires as expected. */
  arts_printf("FAIL: edt_create_remote_group_rejected accepted a group "
              "homed on another rank\n");
  arts_test_fail();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;

  if (arts_get_total_ranks() < 2) {
    arts_printf("FAIL: edt_create_remote_group_rejected needs 2+ ranks\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }

  /* Homed on rank 0 (the creating rank here, via ARTS_HINT_CURRENT_RANK). */
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);
  uint64_t param = (uint64_t)group;
  arts_edt_create(
      prober_edt, 1, &param, 0, NULL,
      &(arts_edt_hint_t){.rank = 1, .worker = ARTS_HINT_ANY_WORKER});
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
