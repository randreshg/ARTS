/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_destroy_during_install -- a destroy that follows its block's create from
 * the creator at once reaches the home before, during or after the create's
 * arrival installs the block; in every order the block is destroyed once, its
 * round begins and ends once, and its name is handed back.
 *
 * On two ranks, rank 1 creates blocks homed on rank 0, each in a create that
 * does not wait for the home:
 *   - LARGE blocks of the 4 GiB class, taking no hold, each destroyed at once
 *     (the class's names go to no magazine, so a name handed back reaches the
 *     home's allocator at the round's end itself);
 *   - SMALL blocks of 64 bytes, taking the create's hold: rank 1 writes each,
 *     releases it and destroys it at once.
 * Where the home answers an acquiring create with the creator's first credit
 * (VAL and INV under the HOME read source, FLUSH, EXCL·PURGE in rank memory)
 * the run holds those answers at the home (ARTS_DB_CREATE_RETURN_HOLD=1): an
 * EDT on rank 0 re-creates itself until the home holds one answer per SMALL
 * create, each held after its arrival installed the block and ran what was
 * parked on it, and the home's destroy rounds rose by one per destroy with
 * none outstanding (ARTS_DEBUG_LANDING_BALANCE); it then opens the hold, and
 * each answer reaches a creator descriptor the destroy's notice retired.
 * Elsewhere nothing is held and the EDT reads instead the arrivals that
 * finished their install (arts_db_create_arrival_hook, stage 1), one per
 * create.  An EDT on rank 1 then re-creates itself until rank 1 ended its one
 * descriptor of each SMALL block (ARTS_DEBUG_DB_QUARANTINE): every count on
 * it, the credit answer's included, was dropped.  Each poll fails the run at
 * its bound.  The run ends after every EDT completed; with the name
 * quarantine its teardown prints no NAMES-INFO line, every name issued having
 * been handed back.
 *
 * The order in which a destroy meets its block's install is the schedule's
 * (two progress threads at the home); the run forces none of them.
 *
 * Arguments: [bound ms] (20000).  Needs the injection hooks, the landing count
 * and the descriptor quarantine.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/db.h"
#include "arts/transport/net.h"

#define HOME 0u
#define CREATOR 1u
#define LARGE 3u
#define SMALL 4u
#define LARGE_BYTES ((uint64_t)4 << 30)
#define WORDS 8u

#if ((defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&             \
     defined(ARTS_READ_SOURCE_HOME)) ||                                        \
    defined(ARTS_VALIDITY_FLUSH) ||                                            \
    (defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_PURGE) &&           \
     !defined(ARTS_USE_CXL))
/* The home answers an acquiring create of a block with bytes with the
 * creator's first credit. */
#define CREDIT_ANSWER 1
#else
#define CREDIT_ANSWER 0
#endif

static long g_bound_ms = 20000L;
/* The home: arrivals that finished their install, counted by the recording
 * hook on the progress thread that runs each (release), read by the poll
 * (acquire). */
static _Atomic(unsigned int) g_installed;

static void record_arrival(arts_guid_t name, int stage) {
  (void)name;
  if (stage == 1) {
    (void)atomic_fetch_add_explicit(&g_installed, 1u, memory_order_release);
  }
}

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

/* Rank 1: re-creates itself until it ended one descriptor per SMALL block
 * since its creates began.  paramv: the descriptors it had ended then, the
 * clock at the first poll. */
static void watch_ended(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[1] != 0u ? paramv[1] : (uint64_t)now_ms();
  uint64_t ended = arts_db_descriptors_ended() - paramv[0];
  if (ended == SMALL) {
    return;
  }
  if (ended > SMALL || now_ms() - (long)since > g_bound_ms) {
    arts_printf("FAIL: db_destroy_during_install: rank 1 ended %lu of its %u "
                "creator descriptors after the home's rounds ended%s\n",
                (unsigned long)ended, SMALL,
                CREDIT_ANSWER ? " and its credit answers were let go" : "");
    fail_and_end();
    return;
  }
  uint64_t pv[2] = {paramv[0], since};
  (void)edt_on(watch_ended, CREATOR, 2, pv, 0);
}

/* Rank 0, re-creating itself until every create's arrival installed its
 * block and every destroy's round began and ended.  paramv: the rounds
 * started before the creates, rank 1's descriptors ended before them, the
 * clock at the first poll. */
static void poll_home(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t base = paramv[0];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  uint64_t started = arts_db_destroy_rounds_started() - base;
  int64_t open = arts_db_destroy_rounds_outstanding();
#if CREDIT_ANSWER
  uint64_t installed = arts_net_db_create_returns_held();
  const uint64_t want = SMALL;
  const char *what = "credit answers held";
#else
  uint64_t installed = atomic_load_explicit(&g_installed, memory_order_acquire);
  const uint64_t want = LARGE + SMALL;
  const char *what = "arrivals installed";
#endif
  bool over = started > LARGE + SMALL || installed > want;
  bool reached = started == LARGE + SMALL && open == 0 && installed == want;
  if (over || (!reached && now_ms() - (long)since > g_bound_ms)) {
    arts_printf("FAIL: db_destroy_during_install: %s: %lu %s (expected %lu), "
                "%lu destroy rounds begun (expected %u), %lld outstanding\n",
                over ? "beyond the creates" : "window not reached",
                (unsigned long)installed, what, (unsigned long)want,
                (unsigned long)started, LARGE + SMALL, (long long)open);
    fail_and_end();
    return;
  }
  if (!reached) {
    uint64_t pv[3] = {paramv[0], paramv[1], since};
    (void)edt_on(poll_home, HOME, 3, pv, 0);
    return;
  }
#if CREDIT_ANSWER
  arts_net_db_create_return_hold_open();
#endif
  uint64_t wpv[2] = {paramv[1], 0u};
  (void)edt_on(watch_ended, CREATOR, 2, wpv, 0);
}

/* Rank 1.  paramv: the home's rounds started before. */
static void creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t ended0 = arts_db_descriptors_ended();
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = HOME;
  for (unsigned int i = 0; i < LARGE + SMALL; i++) {
    bool large = i < LARGE;
    void *p = NULL;
    arts_guid_t g = arts_db_create(
        &p, large ? LARGE_BYTES : WORDS * sizeof(uint64_t), ARTS_DB,
        large ? ARTS_DB_PROP_NO_ACQUIRE : ARTS_DB_PROP_NONE, &dh);
    if (g == NULL_GUID || arts_guid_get_rank(g) != HOME ||
        (!large && p == NULL)) {
      arts_printf("FAIL: db_destroy_during_install: create %u homed on rank "
                  "0 returned no block\n",
                  i);
      fail_and_end();
      return;
    }
    if (!large) {
      for (unsigned int k = 0; k < WORDS; k++) {
        ((uint64_t *)p)[k] = ((uint64_t)i << 32) | k;
      }
      arts_db_release(g);
    }
    arts_db_destroy(g);
  }
  uint64_t pv[3] = {paramv[0], ended0, 0u};
  (void)edt_on(poll_home, HOME, 3, pv, 0);
}

static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: db_destroy_during_install: %u blocks destroyed at once "
                "after their creates, each round begun and ended once\n",
                LARGE + SMALL);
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
    arts_printf("FAIL: db_destroy_during_install needs two ranks\n");
    fail_and_end();
    return;
  }
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  uint64_t cpv[1] = {arts_db_destroy_rounds_started()};
  arts_edt_hint_t ch = ARTS_EDT_HINT_DEFAULTS;
  ch.rank = CREATOR;
  ch.group = group;
  (void)arts_edt_create(creator, 1, cpv, 0, NULL, &ch);
  arts_guid_t f = edt_on(finish, HOME, 0, NULL, 1);
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_bound_ms = strtol(argv[1], NULL, 10);
  }
  arts_db_create_arrival_hook = record_arrival;
  return arts_rt(argc, argv);
}
