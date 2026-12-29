/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_zero_size_remote_write — a block with no bytes, written on a rank that is
 * not its home and then on its home.
 *
 * Every round makes a fresh block of size zero, homed on rank 0, and releases
 * the creator's hold.  A far writer F on another rank takes it for writing,
 * as the only hold of its rank, and gives it up: by its EDT's end, by an
 * explicit release, or by a downgrade's write release, in turn.  A home
 * writer H on rank 0, ordered after F's completion, then takes it for writing
 * and must be admitted: the write right came back to the home.  A checker
 * ordered after H's completion destroys the block and starts the next round.
 * With three ranks or more the far writer alternates between ranks 1 and 2.
 *
 * Nothing is written: a block with no bytes has none.  A release of it
 * publishes nothing, so where the write right goes back to the home unasked,
 * the release that takes the rank's last hold hands it back on its own, with
 * no payload in front of it; where the home revokes it, its next writer's
 * request does.  A right that never comes back leaves H unadmitted and the
 * run to its time limit.
 *
 * Each round's EDTs signal their completion events, which end their EDTs'
 * operations, and the run ends from the last checker, ordered after all of
 * them: the shutdown leaves nothing undone.
 *
 * Argument: the number of rounds (default 24).
 */

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../test_failure_status.h"
#include "arts.h"

#define NAME "db_zero_size_remote_write"
#define ROUNDS 24u

enum { M_END, M_RELEASE, M_DOWNGRADE, M_COUNT };
static const char *const mode_name[M_COUNT] = {
    "the EDT's end", "an explicit release", "a downgrade's write release"};

/* paramv of every EDT of a round. */
enum { P_ROUND, P_ROUNDS, P_DB, P_COUNT };

/* Rank 0's count of the home writers admitted, read by the checkers. */
static _Atomic(uint64_t) g_admitted;

static unsigned int mode_of(uint64_t r) {
  return (unsigned int)((r - 1u) % M_COUNT);
}

static unsigned int far_rank_of(uint64_t r) {
  return arts_get_total_ranks() >= 3u ? 1u + (unsigned int)(r % 2u) : 1u;
}

/* depv[0]: the block, RW, on a rank that is not its home. */
static void far_writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  switch (mode_of(paramv[P_ROUND])) {
  case M_RELEASE:
    arts_db_release(depv[0].guid);
    break;
  case M_DOWNGRADE:
    arts_db_downgrade_release(depv[0].guid);
    break;
  default:
    break; /* the EDT's end releases it */
  }
}

/* depv[0]: the block, RW, on its home; depv[1]: F's completion. */
static void home_writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  (void)atomic_fetch_add_explicit(&g_admitted, 1u, memory_order_relaxed);
}

static void start_round(uint64_t r, uint64_t rounds);

/* depv[0]: H's completion. */
static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t r = paramv[P_ROUND];
  uint64_t rounds = paramv[P_ROUNDS];
  arts_db_destroy((arts_guid_t)paramv[P_DB]);
  uint64_t admitted = atomic_load_explicit(&g_admitted, memory_order_relaxed);
  if (admitted != r) {
    printf("FAIL: " NAME " round %llu: %llu home writers admitted\n",
           (unsigned long long)r, (unsigned long long)admitted);
    arts_test_fail();
  }
  printf(NAME " round %llu (rank %u, %s): the home writer was admitted\n",
         (unsigned long long)r, far_rank_of(r), mode_name[mode_of(r)]);
  if (r < rounds) {
    start_round(r + 1u, rounds);
    return;
  }
  if (arts_test_status() == 0) {
    printf("PASS: " NAME " %llu rounds\n", (unsigned long long)rounds);
  }
  arts_shutdown();
}

/* On rank 0, the block's home. */
static void start_round(uint64_t r, uint64_t rounds) {
  void *ptr = NULL;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = 0u;
  arts_guid_t db = arts_db_create(&ptr, 0u, ARTS_DB, ARTS_DB_PROP_NONE, &h);
  arts_db_release(db);
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  eh.rank = 0u;
  eh.auto_destroy = true;
  arts_guid_t f_done = arts_event_create(&eh);
  arts_guid_t h_done = arts_event_create(&eh);
  uint64_t p[P_COUNT] = {r, rounds, (uint64_t)db};
  arts_guid_t c = arts_edt_create(
      checker, P_COUNT, p, 1, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(h_done, c, 0, DB_MODE_SCALAR);
  arts_guid_t hw =
      arts_edt_create(home_writer, P_COUNT, p, 2, NULL,
                      &(arts_edt_hint_t){.rank = 0u,
                                         .completion_event = h_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(db, hw, 0, DB_MODE_RW);
  arts_add_dependence(f_done, hw, 1, DB_MODE_SCALAR);
  arts_guid_t fw =
      arts_edt_create(far_writer, P_COUNT, p, 1, NULL,
                      &(arts_edt_hint_t){.rank = far_rank_of(r),
                                         .completion_event = f_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(db, fw, 0, DB_MODE_RW);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  int argc = paramc > 0u ? (int)paramv[0] : 0;
  char **argv = paramc > 1u ? (char **)paramv[1] : NULL;
  uint64_t rounds = argc > 1 ? strtoull(argv[1], NULL, 10) : ROUNDS;
  if (argc > 2 || rounds == 0u || arts_get_total_ranks() < 2u) {
    printf("FAIL: " NAME " needs two ranks; argument: [rounds]\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  start_round(1u, rounds);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
