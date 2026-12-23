/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* shutdown_blocked_create_ends — a create homed on another rank, asleep for a
 * name when the run ends, leaves every rank ending.
 *
 * Run with ARTS_DB_NAME_BATCH_HOLD=1, which makes the home hold, as a copy,
 * every refill answer it sends.  Rank 1's creator EDT creates a block homed
 * on rank 0 of a size class of which rank 1 holds no share on two ranks (the
 * 32 GiB class, with ARTS_DB_PROP_NO_ACQUIRE, so nothing is allocated): its
 * lease holds no name, so the create registers as a waiter, asks the home for
 * one and its worker sleeps until the answer is installed.  The home answers
 * and holds the answer.  An EDT on rank 1 re-creates itself until the lease
 * counts the one waiting create, then readies an EDT on rank 0 that
 * re-creates itself until the home holds one answer and then ends the run,
 * so the answer is never sent and rank 1's worker is still asleep in its
 * create when its rank ends.  Each poll fails the run at its bound.
 *
 * The sleeping worker is a thread that never stops: nothing on the way out
 * waits for it, so rank 1's teardown oracle finds a thread still running
 * within its stop bound and skips, and the rank ends with status 0.  The
 * home's teardown frees the held answer unsent and counts its one name as
 * handed out and not created.  A create that returned before its name could
 * arrive, or an end that waits for the sleeping worker, fails the test.
 *
 * Arguments: [bound ms] (20000).  Needs the injection hooks.
 */

#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/gas/db_lease.h"
#include "arts/gas/guid.h"
#include "arts/transport/net.h"

#if !defined(ARTS_DEBUG_INJECTION)
#error "shutdown_blocked_create_ends needs the injection hooks"
#endif

#define RANK_HOME 0u
#define RANK_CREATOR 1u
/* The 32 GiB class: 127 names on a rank, no share of them on two ranks. */
#define BLOCK_SIZE ((uint64_t)32u << 30)

static long g_bound_ms = 20000L;

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  return arts_edt_create(fn, paramc, paramv, 0, NULL, &h);
}

static void fail_and_end(void) {
  arts_test_fail();
  arts_shutdown();
}

/* runs on the creator's rank */
static void creator_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  void *p = NULL;
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = RANK_HOME;
  (void)arts_db_create(&p, BLOCK_SIZE, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
  arts_printf("FAIL: shutdown_blocked_create_ends the create returned before "
              "its name could arrive\n");
  arts_test_fail();
}

/* Runs on the home, re-creating itself until the home holds the refill
 * answer, then ends the run.  paramv: the clock at the first poll. */
static void shutdown_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  uint64_t held = arts_net_db_name_batches_held();
  if (held != 1u) {
    if (held > 1u || now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: shutdown_blocked_create_ends: window not reached: "
                  "the home holds %lu refill answers, expected the one\n",
                  (unsigned long)held);
      fail_and_end();
      return;
    }
    uint64_t pv[1] = {since};
    (void)edt_on(shutdown_edt, RANK_HOME, 1, pv);
    return;
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: shutdown_blocked_create_ends reached shutdown\n");
  }
  arts_shutdown();
}

/* Runs on the creator's rank, re-creating itself until its lease counts the
 * one waiting create.  paramv: the clock at the first poll. */
static void waiter_watch(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  unsigned int cls = (unsigned int)arts_db_szhint_encode(BLOCK_SIZE);
  uint64_t waiting = arts_db_lease_debug_waiters(RANK_HOME, cls);
  if (waiting != 1u) {
    if (waiting > 1u || now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: shutdown_blocked_create_ends: window not reached: "
                  "the lease counts %lu waiting creates, expected the one\n",
                  (unsigned long)waiting);
      fail_and_end();
      return;
    }
    uint64_t pv[1] = {since};
    (void)edt_on(waiter_watch, RANK_CREATOR, 1, pv);
    return;
  }
  uint64_t pv[1] = {0u};
  (void)edt_on(shutdown_edt, RANK_HOME, 1, pv);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != RANK_HOME) {
    arts_printf("FAIL: shutdown_blocked_create_ends needs two ranks, main on "
                "rank %u\n",
                RANK_HOME);
    fail_and_end();
    return;
  }
  (void)edt_on(creator_edt, RANK_CREATOR, 0, NULL);
  uint64_t pv[1] = {0u};
  (void)edt_on(waiter_watch, RANK_CREATOR, 1, pv);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_bound_ms = strtol(argv[1], NULL, 10);
  }
  return arts_rt(argc, argv);
}
