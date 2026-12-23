/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* home_destroy_before_create -- a destroy issued on a block's home rank by an
 * EDT that holds nothing of the block, before the block's create arrived
 * there, waits parked on the block's name and destroys the block the
 * create's arrival installs: its round begins and ends once, and the name is
 * handed back.
 *
 * Run with ARTS_DB_CREATE_HOLD=1 on two ranks.  Rank 1 creates the block,
 * homed on rank 0, taking no hold, in the run's only create homed on another
 * rank: the create returns at once and its MSG_DB_CREATE is held at rank 1.
 * An EDT on rank 0 that names the block only by its GUID destroys it.  An EDT
 * on rank 0 reads the nodes parked on the name (arts_ooo_debug_parked),
 * re-creating itself until the destroy is the one node parked there, failing
 * the run at once on any other node, or with "window not reached" at the
 * bound; it then satisfies an event whose dependent EDT, on rank 1, opens the
 * hold.  The arrival's install runs the destroy on the block it installed: a
 * second EDT on rank 0 re-creates itself until the rank's destroy rounds rose
 * by one and none is outstanding (ARTS_DEBUG_LANDING_BALANCE), failing the
 * run at the bound.  With the name quarantine, the teardown prints no
 * NAMES-INFO line: the name was handed back.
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
#include "arts/ooo.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"

#define HOME 0u
#define CREATOR 1u
#define BYTES 64u

static long g_bound_ms = 20000L;

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static void fail_and_end(void) {
  arts_test_fail();
  arts_shutdown();
}

/* Rank 0, after the open: re-creates itself until the destroy's round began
 * and ended once.  paramv: the rounds started before, the clock at the first
 * poll. */
static void round_check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t base = paramv[0];
  uint64_t since = paramv[1] != 0u ? paramv[1] : (uint64_t)now_ms();
  uint64_t started = arts_db_destroy_rounds_started();
  int64_t open = arts_db_destroy_rounds_outstanding();
  if (started > base + 1u) {
    arts_printf("FAIL: home_destroy_before_create: %lu destroy rounds began "
                "for one destroy\n",
                (unsigned long)(started - base));
    fail_and_end();
    return;
  }
  if (started == base + 1u && open == 0) {
    return;
  }
  if (now_ms() - (long)since > g_bound_ms) {
    arts_printf("FAIL: home_destroy_before_create: the parked destroy's round "
                "did not begin and end once after the open (%lu started, "
                "%lld outstanding)\n",
                (unsigned long)(started - base), (long long)open);
    fail_and_end();
    return;
  }
  uint64_t pv[2] = {base, since};
  (void)edt_on(round_check, HOME, 2, pv, 0);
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
    arts_printf("FAIL: home_destroy_before_create: rank 1 held %lu creates, "
                "expected its one\n",
                (unsigned long)held);
    fail_and_end();
    return;
  }
  arts_net_db_create_hold_open();
}

/* Rank 0, re-creating itself until the destroy is parked on the block's
 * name.  paramv: the block, the opener's event, the clock at the first
 * poll. */
static void poll_parked(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  unsigned int des = arts_ooo_debug_parked(g, OOO_DB_DESTROY, MSG_COUNT);
  unsigned int others = arts_ooo_debug_parked(g, OOO_DB_READ, MSG_COUNT) +
                        arts_ooo_debug_parked(g, OOO_DB_PACKET, MSG_COUNT) +
                        arts_ooo_debug_parked(g, OOO_DB_ACQUIRE, MSG_COUNT);
  if (des > 1u || others != 0u ||
      (des == 0u && now_ms() - (long)since > g_bound_ms)) {
    arts_printf("FAIL: home_destroy_before_create: %s: parked on the block's "
                "name %u destroy(s) and %u other node(s), expected the one "
                "destroy\n",
                des == 0u && others == 0u ? "window not reached"
                                          : "a node beyond the destroy",
                des, others);
    fail_and_end();
    return;
  }
  if (des == 0u) {
    uint64_t pv[3] = {paramv[0], paramv[1], since};
    (void)edt_on(poll_parked, HOME, 3, pv, 0);
    return;
  }
  /* No round can begin while the one destroy is parked. */
  uint64_t rpv[2] = {arts_db_destroy_rounds_started(), 0u};
  arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
  (void)edt_on(round_check, HOME, 2, rpv, 0);
}

/* Rank 0: names the block by its GUID alone.  paramv: the block. */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
}

/* Rank 1. */
static void creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = HOME;
  void *p = NULL;
  arts_guid_t g =
      arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
  if (g == NULL_GUID || arts_guid_get_rank(g) != HOME || p != NULL ||
      arts_net_db_creates_held() != 1u) {
    arts_printf("FAIL: home_destroy_before_create: the create homed on rank 0 "
                "did not return its name at once with its message held\n");
    fail_and_end();
    return;
  }
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t go = arts_event_create(&eh);
  arts_guid_t o = edt_on(opener, CREATOR, 0, NULL, 1);
  arts_add_dependence(go, o, 0, DB_MODE_SCALAR);
  uint64_t ppv[3] = {(uint64_t)g, (uint64_t)go, 0u};
  (void)edt_on(poll_parked, HOME, 3, ppv, 0);
  uint64_t dpv[1] = {(uint64_t)g};
  (void)edt_on(destroyer, HOME, 1, dpv, 0);
}

static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: home_destroy_before_create: the home rank's destroy "
                "parked before the create and its round began and ended once "
                "on the installed block\n");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u) {
    arts_printf("FAIL: home_destroy_before_create needs two ranks\n");
    fail_and_end();
    return;
  }
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  arts_edt_hint_t ch = ARTS_EDT_HINT_DEFAULTS;
  ch.rank = CREATOR;
  ch.group = group;
  (void)arts_edt_create(creator, 0, NULL, 0, NULL, &ch);
  arts_guid_t f = edt_on(finish, HOME, 0, NULL, 1);
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_bound_ms = strtol(argv[1], NULL, 10);
  }
  return arts_rt(argc, argv);
}
