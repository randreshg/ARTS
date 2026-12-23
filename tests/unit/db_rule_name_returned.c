/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_rule_name_returned -- a name of another rank's share, whose block that
 * rank created and destroyed, returns to its home's allocator at its round's
 * end though the home never issued a name of its class, and a batch of the
 * home hands it out again before any fresh name.
 *
 * Two ranks: rank 0 the home, which never creates a block of the 4 GiB class
 * (1,023 names on a rank; on two ranks the other rank's share is k = 7 of
 * them, so the home's allocator starts with slots' = 1,016; no thread keeps a
 * magazine of so small a class, so every give reaches its bitmap of returned
 * names).  No block takes a hold (ARTS_DB_PROP_NO_ACQUIRE), so nothing is
 * allocated for one.
 *   1. The home's allocator holds slots' names of the class.
 *   2. Rank 1 creates three blocks of the class homed on rank 0, which take
 *      slots of its share and leave four of it held, so no request of names
 *      leaves, and destroys them.  Each round gives its name back at the
 *      home, into the bitmap over a share position, which the create's
 *      arrival covered; an EDT on the home waits until its allocator holds
 *      slots' + 3 names.
 *   3. Rank 1 creates four more blocks of its share; the first leaves three
 *      held and asks the home for four names.  The home's EDT waits until its
 *      allocator holds slots' + 3 - 4 names and its frontier issued one name
 *      (failing at once on more): the batch took the three returned names
 *      before one fresh one.
 *   4. Rank 1 then destroys the four blocks, and the home's EDT waits until
 *      its allocator holds slots' + 3 names again.
 * Every wait is an EDT that re-creates itself and fails the run at its bound.
 * Every EDT but main_edt and the one that ends the run is in one group (what
 * a member creates joins it), and the run ends from an EDT that waits for the
 * group, after the home's verdict: so the end follows the completion of every
 * EDT but main_edt.
 *
 * Arguments: [bound ms] (20000).  Needs no debug facility.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/gas/db_names.h"
#include "arts/gas/guid.h"
#include "arts/utils/stdatomic_compat.h"

#define HOME 0u
#define CREATOR 1u
#define SIZE_4G ((uint64_t)4u << 30)
#define FIRST 3u
#define SECOND 4u

static long g_bound_ms = 20000L;
static unsigned int g_cls;

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* An EDT in `group` (NULL_GUID: the creator's current group). */
static arts_guid_t edt_in(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t group) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.group = group;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc) {
  return edt_in(fn, rank, paramc, paramv, depc, NULL_GUID);
}

/* Rank 0: the home's verdict, set before its completion, which the end
 * follows. */
static _Atomic(unsigned int) g_judged;

static void fail_and_end(void) {
  arts_test_fail();
  arts_shutdown();
}

/* Rank 1: n creates of the class homed on rank 0, each a slot of rank 1's
 * share, into g.  Returns false on a failure it reported. */
static bool create_share(unsigned int n, const char *step, arts_guid_t *g) {
  uint64_t k = arts_db_names_share(g_cls);
  for (unsigned int i = 0; i < n; i++) {
    arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
    dh.rank = HOME;
    void *p = NULL;
    g[i] = arts_db_create(&p, SIZE_4G, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
    uint64_t slot = g[i] != NULL_GUID ? arts_db_name_slot(g[i]) : 0u;
    if (g[i] == NULL_GUID || p != NULL || arts_guid_get_rank(g[i]) != HOME ||
        (unsigned int)ARTS_GUID_DB_GET_SZHINT(g[i]) != g_cls ||
        slot < CREATOR * k || slot >= (CREATOR + 1u) * k) {
      arts_printf("FAIL: db_rule_name_returned %s: create %u returned %lu, "
                  "not a slot of rank 1's share [%lu, %lu) of class %u\n",
                  step, i, (unsigned long)g[i], (unsigned long)(CREATOR * k),
                  (unsigned long)((CREATOR + 1u) * k), g_cls);
      fail_and_end();
      return false;
    }
  }
  return true;
}

/* Rank 0, re-creating itself until the class's allocator holds the names the
 * step expects.  paramv: the step, the clock at the first poll, then the
 * second step's blocks. */
static void home_wait(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]);

/* Rank 1.  paramv: the blocks to destroy. */
static void destroy_second(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  for (uint32_t i = 0; i < paramc; i++) {
    arts_db_destroy((arts_guid_t)paramv[i]);
  }
  uint64_t pv[2] = {4u, 0u};
  (void)edt_on(home_wait, HOME, 2, pv, 0);
}

/* Rank 1. */
static void second(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_guid_t g[SECOND];
  if (!create_share(SECOND, "second", g)) {
    return;
  }
  uint64_t pv[2 + SECOND] = {3u, 0u};
  for (unsigned int i = 0; i < SECOND; i++) {
    pv[2 + i] = (uint64_t)g[i];
  }
  (void)edt_on(home_wait, HOME, 2 + SECOND, pv, 0);
}

/* Rank 1. */
static void first(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_db_names_share(g_cls) != 7u) {
    arts_printf("FAIL: db_rule_name_returned: class %u has a share of %lu on "
                "%u ranks, expected 7\n",
                g_cls, (unsigned long)arts_db_names_share(g_cls),
                arts_get_total_ranks());
    fail_and_end();
    return;
  }
  arts_guid_t g[FIRST];
  if (!create_share(FIRST, "first", g)) {
    return;
  }
  for (unsigned int i = 0; i < FIRST; i++) {
    arts_db_destroy(g[i]);
  }
  uint64_t pv[2] = {2u, 0u};
  (void)edt_on(home_wait, HOME, 2, pv, 0);
}

static void home_wait(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  unsigned int step = (unsigned int)paramv[0];
  uint64_t since = paramv[1] != 0u ? paramv[1] : (uint64_t)now_ms();
  uint64_t home = arts_db_names_home_slots(g_cls);
  /* Step 2: the three names given back.  Step 3: the batch taken, the second
   * step's blocks alive, and its one fresh name taken: the batch reserves
   * before it obtains, so its frontier may move after its avail does.  Step
   * 4: those four names given back too.  Both counts are values with no
   * edge, polled until they read what the step leaves. */
  uint64_t want = step == 3u ? home + FIRST - SECOND : home + FIRST;
  uint64_t avail = arts_db_names_avail(g_cls);
  uint64_t next = arts_db_names_frontier(g_cls);
  if (next > SECOND - FIRST) {
    arts_printf("FAIL: db_rule_name_returned: a batch of %u names took %lu "
                "fresh ones with %u returned names in the allocator, "
                "expected %u\n",
                SECOND, (unsigned long)next, FIRST, SECOND - FIRST);
    fail_and_end();
    return;
  }
  if (avail != want || (step == 3u && next != SECOND - FIRST)) {
    if (now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: db_rule_name_returned step %u: window not reached: "
                  "the home's allocator holds %lu names of class %u and "
                  "issued %lu fresh, expected %lu\n",
                  step, (unsigned long)avail, g_cls, (unsigned long)next,
                  (unsigned long)want);
      fail_and_end();
      return;
    }
    uint64_t pv[2 + SECOND];
    for (uint32_t i = 0; i < paramc; i++) {
      pv[i] = paramv[i];
    }
    pv[1] = since;
    (void)edt_on(home_wait, HOME, paramc, pv, 0);
    return;
  }
  if (step == 2u) {
    if (next != 0u) {
      arts_printf("FAIL: db_rule_name_returned: the home issued %lu fresh "
                  "names of class %u, which it never takes\n",
                  (unsigned long)next, g_cls);
      fail_and_end();
      return;
    }
    (void)edt_on(second, CREATOR, 0, NULL, 0);
    return;
  }
  if (step == 3u) {
    (void)edt_on(destroy_second, CREATOR, SECOND, paramv + 2, 0);
    return;
  }
  atomic_store_explicit(&g_judged, 1u, memory_order_relaxed);
}

/* Rank 0, once every EDT of the test completed: the verdict and the end. */
static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (atomic_load_explicit(&g_judged, memory_order_relaxed) == 0u) {
    arts_printf(
        "FAIL: db_rule_name_returned: every EDT completed before the home's "
        "verdict\n");
    arts_test_fail();
  } else if (arts_test_status() == 0) {
    arts_printf("PASS: db_rule_name_returned: %u names of rank 1's share "
                "returned to the home's allocator and were handed out again "
                "before a fresh name\n",
                FIRST);
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != HOME) {
    arts_printf("FAIL: db_rule_name_returned needs two ranks, main on rank "
                "0\n");
    fail_and_end();
    return;
  }
  uint64_t home = arts_db_names_home_slots(g_cls);
  uint64_t avail = arts_db_names_avail(g_cls);
  if (home != arts_db_class_slots(g_cls) - 7u || avail != home) {
    arts_printf("FAIL: db_rule_name_returned: the home's allocator starts "
                "with %lu names of class %u, its own %lu, expected the "
                "class's %lu less one share of 7\n",
                (unsigned long)avail, g_cls, (unsigned long)home,
                (unsigned long)arts_db_class_slots(g_cls));
    fail_and_end();
    return;
  }
  /* The test's group: every EDT from here on is a member or created by one;
   * the end waits for it. */
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  (void)edt_in(first, CREATOR, 0, NULL, 0, group);
  arts_guid_t f = edt_on(finish, HOME, 0, NULL, 1);
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_bound_ms = strtol(argv[1], NULL, 10);
  }
  g_cls = (unsigned int)arts_db_szhint_encode(SIZE_4G);
  return arts_rt(argc, argv);
}
