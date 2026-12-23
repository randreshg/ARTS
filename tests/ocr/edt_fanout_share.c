/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* edt_fanout_share — one event's fire readies many EDTs, and every one of
 * them runs once with its blocks, whichever thread fires and whichever
 * threads make the deliveries.
 *
 * A round has FAN dependent EDTs, spread over the ranks, on three latches of
 * one rank: `go`, `mid`, which depends on `go`, and `inner`, which depends on
 * `mid`.  Each event is registered among its latch's EDTs, not after them,
 * so a fire delivers to EDTs before and after the event it also fires.  All
 * of it is registered by the round's EDT, on the latches' rank, before it
 * creates the EDT that satisfies `go`: every dependent is on its latch when
 * the latch fires.  That EDT runs on the latches' rank in half of the rounds
 * and on the next rank in the other half, where its satisfy is a message and
 * the latches' rank fires from the thread that handles it; the rank of the
 * latches moves round by round.
 *
 * A dependent holds a block of its own for writing and one block all of them
 * share for reading; it checks the shared block's word and adds the round's
 * number to its own block's word.  A checker on rank 0, ordered after every
 * dependent of the round, holds all FAN blocks for reading and requires each
 * word to be the sum of the rounds so far; the next round starts after the
 * checker's release of the blocks.
 */

#include <stdint.h>

#include "../test_failure_status.h"
#include "arts.h"

#define FAN 64u
#define ROUNDS 20u
#define SHARED_WORD 0x5eedf00du
/* A round's parameters: its number, the shared block, the FAN blocks. */
#define ROUND_PARAMC (2u + FAN)

static void fail(const char *what, uint64_t a, uint64_t b) {
  arts_printf("FAIL: edt_fanout_share: %s (%llu, %llu)\n", what,
              (unsigned long long)a, (unsigned long long)b);
  arts_test_fail();
}

/* [round, index]; slots: its block (write), the shared block (read), its
 * latch. */
static void dependent(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (*(const uint64_t *)depv[1].ptr != SHARED_WORD) {
    fail("a dependent read another word in the shared block", paramv[1],
         *(const uint64_t *)depv[1].ptr);
  }
  *(uint64_t *)depv[0].ptr += paramv[0];
}

/* [the latch] */
static void firer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_event_satisfy_slot((arts_guid_t)paramv[0], NULL_GUID,
                          ARTS_EVENT_LATCH_DECR_SLOT);
}

static void round_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]);

/* A round's parameters; slots: the FAN blocks (read), the round's
 * completions. */
static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const uint64_t want = paramv[0] * (paramv[0] + 1u) / 2u;
  for (unsigned int i = 0; i < FAN; i++) {
    if (*(const uint64_t *)depv[i].ptr != want) {
      fail("a dependent's block does not hold every round once", i,
           *(const uint64_t *)depv[i].ptr);
    }
  }
}

/* A round's parameters; slot: the round's checker's completion. */
static void after_checker(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  if (paramv[0] < ROUNDS) {
    uint64_t p[ROUND_PARAMC];
    for (unsigned int i = 0; i < ROUND_PARAMC; i++) {
      p[i] = paramv[i];
    }
    p[0] = paramv[0] + 1u;
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = (unsigned int)(p[0] % arts_get_total_ranks());
    (void)arts_edt_create(round_edt, paramc, p, 0, NULL, &h);
    return;
  }
  for (unsigned int i = 0; i < FAN + 1u; i++) {
    arts_db_destroy((arts_guid_t)paramv[1u + i]);
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_fanout_share\n");
  }
  arts_shutdown();
}

static arts_guid_t latch_here(int32_t count) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(count);
  h.rank = arts_get_current_rank();
  h.auto_destroy = true;
  return arts_event_create(&h);
}

/* A round's parameters.  Runs on the rank of the round's latches. */
static void round_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  const uint64_t round = paramv[0];
  const arts_guid_t shared = (arts_guid_t)paramv[1];
  const arts_guid_t *own = (const arts_guid_t *)&paramv[2];
  const unsigned int ranks = arts_get_total_ranks();
  const unsigned int here = arts_get_current_rank();

  arts_guid_t done = latch_here((int32_t)FAN);
  arts_guid_t checked = latch_here(1);
  arts_edt_hint_t ch = ARTS_EDT_HINT_DEFAULTS;
  ch.rank = 0u;
  arts_guid_t after =
      arts_edt_create(after_checker, paramc, paramv, 1, NULL, &ch);
  arts_add_dependence(checked, after, 0, DB_MODE_SCALAR);
  ch.completion_event = checked;
  arts_guid_t c = arts_edt_create(checker, paramc, paramv, FAN + 1u, NULL, &ch);
  for (unsigned int i = 0; i < FAN; i++) {
    arts_add_dependence(own[i], c, i, DB_MODE_RO);
  }
  arts_add_dependence(done, c, FAN, DB_MODE_SCALAR);

  arts_guid_t latch[3] = {latch_here(1), latch_here(1), latch_here(1)};
  for (unsigned int i = 0; i < FAN; i++) {
    if (i == FAN / 2u) {
      arts_event_add_dependence_to_event(latch[0], latch[1],
                                         ARTS_EVENT_LATCH_DECR_SLOT);
      arts_event_add_dependence_to_event(latch[1], latch[2],
                                         ARTS_EVENT_LATCH_DECR_SLOT);
    }
    uint64_t p[2] = {round, i};
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = i % ranks;
    h.completion_event = done;
    arts_guid_t e = arts_edt_create(dependent, 2, p, 3, NULL, &h);
    arts_add_dependence(own[i], e, 0, DB_MODE_RW);
    arts_add_dependence(shared, e, 1, DB_MODE_RO);
    /* Half of them on `go`, a quarter on each of the others. */
    arts_add_dependence(latch[i % 4u < 2u ? 0u : i % 4u - 1u], e, 2,
                        DB_MODE_SCALAR);
  }

  uint64_t go = (uint64_t)latch[0];
  arts_edt_hint_t fh = ARTS_EDT_HINT_DEFAULTS;
  fh.rank = ((round / ranks) % 2u == 1u) ? (here + 1u) % ranks : here;
  (void)arts_edt_create(firer, 1, &go, 0, NULL, &fh);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t p[ROUND_PARAMC];
  void *ptr = NULL;
  p[0] = 1u;
  p[1] = (uint64_t)arts_db_create(&ptr, sizeof(uint64_t), ARTS_DB, 0, NULL);
  *(uint64_t *)ptr = SHARED_WORD;
  arts_db_release((arts_guid_t)p[1]);
  for (unsigned int i = 0; i < FAN; i++) {
    p[2u + i] =
        (uint64_t)arts_db_create(&ptr, sizeof(uint64_t), ARTS_DB, 0, NULL);
    *(uint64_t *)ptr = 0u;
    arts_db_release((arts_guid_t)p[2u + i]);
  }
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 1u % arts_get_total_ranks();
  (void)arts_edt_create(round_edt, ROUND_PARAMC, p, 0, NULL, &h);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
