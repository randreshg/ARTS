/* SPDX-License-Identifier: Apache-2.0
 *
 * A use of a destroyed block's name is held while the name is kept out of
 * use.  One EDT creates a block B, destroys it (no other rank cached it, so
 * its destroy round ends inside the call, the block leaves its route slot and
 * the name is handed back on this worker) and at once creates a block of B's
 * size class.  With the name quarantine the new block gets another name.  A
 * task that then names B in a slot reaches B's home, this rank, which holds
 * no block under the name: the acquire parks on B's route slot, as an acquire
 * made before the block's create does, and the task's body does not run.  A
 * name the allocator handed out again at once would let the next block's
 * install serve the parked acquire, and the body would print the FAIL line.
 *
 * An EDT that re-creates itself reads the number of acquires parked on B's
 * name (arts_ooo_debug_parked) until it is exactly one, within a bound, and
 * records its verdict.  Every EDT that completes, but main_edt and the one
 * that ends the run, is in one group (what a member creates joins it), and the
 * run ends, with status 0, from an EDT that waits for the group.  The task,
 * which never completes, is created outside the group and given B's name by a
 * member.  The parked acquire and the task it belongs to are work the end
 * leaves undone: where the teardown's walk runs its count line reads one
 * parked node and one admitted EDT, and no violation.
 */
#include "arts.h"
#include "arts/ooo.h"
#include "arts/transport/protocol.h"

#include "../test_failure_status.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define NAME "db_name_quarantine_catches"
#define BYTES 64u
#define BOUND_MS 20000L

static _Atomic(unsigned int) g_stale_ran;
/* Set by the poll that saw the park, read by the EDT that ends the run once
 * the group completed. */
static _Atomic(unsigned int) g_judged;

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* The stale name's slot was served: B resolved to a block. */
static void stale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_stale_ran, 1u, memory_order_relaxed);
  arts_printf("FAIL: " NAME " a destroyed block's name was served\n");
  arts_test_fail();
  arts_shutdown();
}

/* paramv: B, the clock at the first poll (0 before it). */
static void watch(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t b = (arts_guid_t)paramv[0];
  uint64_t since = paramv[1] != 0u ? paramv[1] : (uint64_t)now_ms();
  unsigned int parked = arts_ooo_debug_parked(b, OOO_DB_ACQUIRE, MSG_COUNT);
  if (parked > 1u) {
    arts_printf("FAIL: " NAME " %u acquires parked on the one stale name\n",
                parked);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  if (parked == 0u) {
    if (now_ms() - (long)since > BOUND_MS) {
      arts_printf("FAIL: " NAME
                  " window not reached: the stale acquire did not "
                  "park\n");
      arts_test_fail();
      arts_shutdown();
      return;
    }
    uint64_t pv[2] = {(uint64_t)b, since};
    arts_edt_hint_t eh = ARTS_EDT_HINT_DEFAULTS;
    eh.rank = arts_get_current_rank();
    (void)arts_edt_create(watch, 2, pv, 0, NULL, &eh);
    return;
  }
  atomic_store_explicit(&g_judged, 1u, memory_order_relaxed);
}

/* Once every EDT of the group completed: the verdict and the end. */
static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (atomic_load_explicit(&g_judged, memory_order_relaxed) == 0u) {
    arts_printf("FAIL: " NAME " every EDT completed before the poll's "
                "verdict\n");
    arts_test_fail();
  } else if (atomic_load_explicit(&g_stale_ran, memory_order_relaxed) == 0u) {
    arts_printf("PASS: " NAME " the stale acquire parked at its home and was "
                "not served\n");
  }
  arts_shutdown();
}

/* paramv: the task whose slot names B. */
static void body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = arts_get_current_rank();
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &h);
  if (b == NULL_GUID || p == NULL) {
    arts_printf("FAIL: " NAME " the create returned no block\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_db_destroy(b);
  arts_guid_t c =
      arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &h);
  if (c == NULL_GUID || c == b) {
    arts_printf("FAIL: " NAME " the next create of the class got the name just "
                "destroyed\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 0, b, DB_MODE_RO);
  arts_edt_hint_t eh = ARTS_EDT_HINT_DEFAULTS;
  eh.rank = arts_get_current_rank();
  uint64_t pv[2] = {(uint64_t)b, 0u};
  (void)arts_edt_create(watch, 2, pv, 0, NULL, &eh);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_edt_hint_t eh = ARTS_EDT_HINT_DEFAULTS;
  eh.rank = arts_get_current_rank();
  /* Outside the group: its acquire parks and it never completes. */
  uint64_t t = (uint64_t)arts_edt_create(stale, 0, NULL, 1, NULL, &eh);
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  arts_edt_hint_t bh = eh;
  bh.group = group;
  (void)arts_edt_create(body, 1, &t, 0, NULL, &bh);
  arts_guid_t f = arts_edt_create(finish, 0, NULL, 1, NULL, &eh);
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
