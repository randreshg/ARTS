/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_rule_name_second_life -- a name whose first block its home created and
 * destroyed is handed out again, by a batch, to another rank's create, and a
 * destroy that names it before that create arrived waits at the home and
 * destroys the second block once the create installs it.
 *
 * Run with ARTS_DB_CREATE_HOLD=1 on two ranks: rank 0 the home, rank 1 the
 * creator.  Blocks of the 32 GiB class (127 names on a rank, no share of them
 * on two ranks, and no magazine or ring of so small a class, so a give
 * reaches the class's bitmap and the next take finds it there), which take no
 * hold (ARTS_DB_PROP_NO_ACQUIRE), so nothing is allocated for one.
 *   1. Rank 0 creates a block of the class on itself and destroys it; an EDT
 *      on rank 0 waits until the round began and ended (the landing count),
 *      so its name is back in the home's allocator.
 *   2. Rank 1 creates a block of the class homed on rank 0: holding no share
 *      of it, it asks the home for one name, which the home takes from the
 *      names handed back before any fresh one, so the create returns the
 *      first block's name.  Its message is held at rank 1.  Rank 1 then
 *      destroys the block by that name: the destroy finds no block at the
 *      home and parks on the name.
 *   3. An EDT on rank 0 reads the nodes parked on the name until the destroy
 *      is the one node there (failing on any other, and with "window not
 *      reached" at the bound) and no round began since step 1, then has rank
 *      1 open its hold.  The create's arrival installs the second block and
 *      runs the parked destroy on it: exactly one more round begins and ends,
 *      after the arrival installed the name (the arrival hook), and the name
 *      returns to the allocator, so the home's teardown prints no NAMES-INFO
 *      line.
 * Every EDT but main_edt and the one that ends the run is in one group (what
 * a member creates joins it), and the run ends from an EDT that waits for the
 * group, after the home's verdict: so the end follows the completion of every
 * EDT but main_edt.
 *
 * Arguments: [bound ms] (20000).  Needs the injection hooks and the landing
 * count.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/db.h"
#include "arts/gas/db_names.h"
#include "arts/gas/guid.h"
#include "arts/ooo.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/stdatomic_compat.h"

#if !defined(ARTS_DEBUG_INJECTION) || !defined(ARTS_DEBUG_LANDING_BALANCE)
#error                                                                         \
    "db_rule_name_second_life needs the injection hooks and the landing count"
#endif

#define HOME 0u
#define CREATOR 1u
#define SIZE_32G ((uint64_t)32u << 30)

static long g_bound_ms = 20000L;
/* Rank 0: the name the test watches, and the arrival hook's count of its
 * installs, written by the progress thread that runs the arrival. */
static _Atomic(uint64_t) g_watched;
static _Atomic(uint64_t) g_installed;

static void on_arrival(arts_guid_t name, int stage) {
  if (stage == 1 && (uint64_t)name == atomic_load_explicit(
                                          &g_watched, memory_order_relaxed)) {
    atomic_fetch_add_explicit(&g_installed, 1u, memory_order_release);
  }
}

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

/* Rank 0, after the open: the second life's round began and ended once, on
 * the block the arrival installed.  paramv: the name, the rounds begun before
 * the open, the clock at the first poll. */
static void second_round(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t base = paramv[1];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  uint64_t started = arts_db_destroy_rounds_started();
  int64_t open = arts_db_destroy_rounds_outstanding();
  uint64_t installed = atomic_load_explicit(&g_installed, memory_order_acquire);
  if (started > base + 1u || installed > 1u) {
    arts_printf("FAIL: db_rule_name_second_life: %lu rounds began and %lu "
                "creates of the name arrived after the open, expected one "
                "each\n",
                (unsigned long)(started - base), (unsigned long)installed);
    fail_and_end();
    return;
  }
  if (started != base + 1u || open != 0 || installed != 1u) {
    if (now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: db_rule_name_second_life: window not reached: after "
                  "the open %lu rounds began, %lld outstanding, %lu creates "
                  "of the name arrived\n",
                  (unsigned long)(started - base), (long long)open,
                  (unsigned long)installed);
      fail_and_end();
      return;
    }
    uint64_t pv[3] = {paramv[0], base, since};
    (void)edt_on(second_round, HOME, 3, pv, 0);
    return;
  }
  if (arts_ooo_debug_parked((arts_guid_t)paramv[0], OOO_DB_PACKET, MSG_COUNT) !=
      0u) {
    arts_printf("FAIL: db_rule_name_second_life: a node is still parked on "
                "the name after its second life's round\n");
    fail_and_end();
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
    arts_printf("FAIL: db_rule_name_second_life: every EDT completed before "
                "the home's verdict\n");
    arts_test_fail();
  } else if (arts_test_status() == 0) {
    arts_printf("PASS: db_rule_name_second_life: the name's second life was "
                "handed to rank 1 and destroyed by the destroy parked before "
                "its create\n");
  }
  arts_shutdown();
}

/* Rank 1, once the home saw the destroy parked. */
static void opener(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t held = arts_net_db_creates_held();
  if (held != 1u) {
    arts_printf("FAIL: db_rule_name_second_life: rank 1 holds %lu creates, "
                "expected its one\n",
                (unsigned long)held);
    fail_and_end();
    return;
  }
  arts_net_db_create_hold_open();
}

/* Rank 0, re-creating itself until rank 1's destroy is the one node parked on
 * the name.  paramv: the name, the opener's event, the rounds begun after the
 * first life, the clock at the first poll. */
static void poll_parked(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  uint64_t base = paramv[2];
  uint64_t since = paramv[3] != 0u ? paramv[3] : (uint64_t)now_ms();
  unsigned int des = arts_ooo_debug_parked(g, OOO_DB_PACKET, MSG_DB_DESTROY);
  unsigned int all = arts_ooo_debug_parked(g, OOO_DB_PACKET, MSG_COUNT) +
                     arts_ooo_debug_parked(g, OOO_DB_READ, MSG_COUNT) +
                     arts_ooo_debug_parked(g, OOO_DB_ACQUIRE, MSG_COUNT) +
                     arts_ooo_debug_parked(g, OOO_DB_DESTROY, MSG_COUNT);
  uint64_t started = arts_db_destroy_rounds_started();
  if (des > 1u || all != des || started != base ||
      atomic_load_explicit(&g_installed, memory_order_acquire) != 0u ||
      (des == 0u && now_ms() - (long)since > g_bound_ms)) {
    arts_printf("FAIL: db_rule_name_second_life: %s: %u destroy(s) and %u "
                "other node(s) parked on the name, %lu rounds begun and %lu "
                "creates arrived since the first life\n",
                des == 0u && all == 0u ? "window not reached"
                                       : "more than the one parked destroy",
                des, all - des, (unsigned long)(started - base),
                (unsigned long)atomic_load_explicit(&g_installed,
                                                    memory_order_acquire));
    fail_and_end();
    return;
  }
  if (des == 0u) {
    uint64_t pv[4] = {paramv[0], paramv[1], base, since};
    (void)edt_on(poll_parked, HOME, 4, pv, 0);
    return;
  }
  arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
  uint64_t pv[3] = {paramv[0], base, 0u};
  (void)edt_on(second_round, HOME, 3, pv, 0);
}

/* Rank 1: the second life's create and its destroy.  paramv: the first
 * life's name, the rounds begun after it. */
static void second_life(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t first = (arts_guid_t)paramv[0];
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = HOME;
  void *p = NULL;
  arts_guid_t g =
      arts_db_create(&p, SIZE_32G, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
  if (g != first || p != NULL || arts_net_db_creates_held() != 1u) {
    arts_printf("FAIL: db_rule_name_second_life: rank 1's create returned "
                "%lu with %lu creates held, expected the first life's name "
                "%lu, taken by the home's batch from the names handed back, "
                "with its message held\n",
                (unsigned long)g, (unsigned long)arts_net_db_creates_held(),
                (unsigned long)first);
    fail_and_end();
    return;
  }
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  eh.rank = CREATOR;
  arts_guid_t go = arts_event_create(&eh);
  arts_guid_t o = edt_on(opener, CREATOR, 0, NULL, 1);
  arts_add_dependence(go, o, 0, DB_MODE_SCALAR);
  arts_db_destroy(g);
  uint64_t pv[4] = {(uint64_t)g, (uint64_t)go, paramv[1], 0u};
  (void)edt_on(poll_parked, HOME, 4, pv, 0);
}

/* Rank 0, re-creating itself until the first life's round began and ended.
 * paramv: the name, the rounds begun before it, the clock at the first
 * poll. */
static void first_round(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t base = paramv[1];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  uint64_t started = arts_db_destroy_rounds_started();
  int64_t open = arts_db_destroy_rounds_outstanding();
  if (started != base + 1u || open != 0) {
    if (started > base + 1u || now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: db_rule_name_second_life: the first life's round: "
                  "%lu began, %lld outstanding\n",
                  (unsigned long)(started - base), (long long)open);
      fail_and_end();
      return;
    }
    uint64_t pv[3] = {paramv[0], base, since};
    (void)edt_on(first_round, HOME, 3, pv, 0);
    return;
  }
  uint64_t pv[2] = {paramv[0], started};
  (void)edt_on(second_life, CREATOR, 2, pv, 0);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != HOME) {
    arts_printf("FAIL: db_rule_name_second_life needs two ranks, main on rank "
                "0\n");
    fail_and_end();
    return;
  }
  unsigned int cls = (unsigned int)arts_db_szhint_encode(SIZE_32G);
  if (arts_db_names_share(cls) != 0u) {
    arts_printf("FAIL: db_rule_name_second_life: class %u has a share on two "
                "ranks\n",
                cls);
    fail_and_end();
    return;
  }
  uint64_t base = arts_db_destroy_rounds_started();
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = HOME;
  void *p = NULL;
  arts_guid_t g =
      arts_db_create(&p, SIZE_32G, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
  if (g == NULL_GUID || arts_guid_get_rank(g) != HOME) {
    arts_printf("FAIL: db_rule_name_second_life: the home's create returned "
                "%lu\n",
                (unsigned long)g);
    fail_and_end();
    return;
  }
  atomic_store_explicit(&g_watched, (uint64_t)g, memory_order_relaxed);
  arts_db_destroy(g);
  /* The test's group: every EDT from here on is a member or created by one;
   * the end waits for it. */
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  uint64_t pv[3] = {(uint64_t)g, base, 0u};
  (void)edt_in(first_round, HOME, 3, pv, 0, group);
  arts_guid_t f = edt_on(finish, HOME, 0, NULL, 1);
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_bound_ms = strtol(argv[1], NULL, 10);
  }
  arts_db_create_arrival_hook = on_arrival;
  return arts_rt(argc, argv);
}
