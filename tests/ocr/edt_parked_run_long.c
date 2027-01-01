/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* edt_parked_run_long — a long run of an EDT's operations parked behind its
 * releases, run to its end by whoever closes the releases' waits.
 *
 * E, on rank 1, holds the blocks Y and X (homed on rank 0) and 64 sibling
 * blocks for writing.  It writes them all, releases Y and then X, then
 * satisfies a slot of each of 4,096 successors, then releases the siblings
 * one by one, and ends.  A release whose bytes go to another rank's home may
 * hold E's later synchronizing operations until the home has them, but
 * nothing bounds how many: every satisfy must take effect, after both
 * releases, so each successor reads E's bytes and the value its satisfy
 * carried, once.  The even successors run on rank 0 and read X there; the
 * odd ones run on rank 1 and read Y there, from the copy their acquire takes
 * on the thread that runs their satisfy (a fetch where the protocol asks the
 * home for one, a hit where rank 1 keeps the write grant).  The siblings'
 * releases name other blocks, and E's end follows them.  A final EDT on rank
 * 0, ordered after the group of E and every successor, finds every successor
 * run once and E's bytes in X, Y and each sibling.  X is a large block: its
 * release's answer follows the transfer of its whole length to the home.
 * Whether the satisfies wait, and how many, follows when the answers come,
 * which a program cannot observe: the test soaks the queue as the runtime
 * runs it, and a whitebox unit of the queue forces the long parked run.
 * Every pair of write acquisitions of a block is ordered, so the program is
 * valid under CDAG as well.
 *
 * A successor that never runs is reported by the test's timeout; a failed
 * check by the exit status.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "../test_failure_status.h"
#include "arts.h"

#define NSUCC 4096u
#define NSIB 64u
#define X_WORDS (128u * 1024u)
#define S_WORDS 8u
/* Y's index among the small blocks: after the siblings. */
#define Y_INDEX NSIB

static uint64_t x_before(uint64_t j) { return 0xB000000000000000ull | j; }
static uint64_t x_written(uint64_t j) { return 0xE000000000000000ull | j; }
static uint64_t s_before(unsigned int i, uint64_t j) {
  return 0xB500000000000000ull | ((uint64_t)i << 8) | j;
}
static uint64_t s_written(unsigned int i, uint64_t j) {
  return 0xE500000000000000ull | ((uint64_t)i << 8) | j;
}
/* The value E's satisfy carries to successor k: no rank field, so it names
 * nothing. */
static arts_guid_t value_of(uint64_t k) {
  return (arts_guid_t)(0x7000000ull + k);
}

/* Rank 0's record of the successors' runs, read by the final EDT after the
 * group that counts every successor fired. */
static _Atomic(unsigned int) g_runs[NSUCC];

static void fail(const char *what) {
  printf("FAIL: edt_parked_run_long: %s\n", what);
  arts_test_fail();
}

/* paramv[0]: k.  depv[0]: X for an even k, Y for an odd one, read; depv[1]:
 * E's satisfy. */
static void successor(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t k = paramv[0];
  if (k >= NSUCC) {
    fail("a successor of no index ran");
    return;
  }
  if (atomic_fetch_add_explicit(&g_runs[k], 1u, memory_order_relaxed) != 0u) {
    fail("a successor ran twice");
  }
  if (depv[1].guid != value_of(k)) {
    fail("a successor's slot carries another value than its satisfy's");
  }
  if ((k & 1u) != 0u) {
    const uint64_t *y = (const uint64_t *)depv[0].ptr;
    for (uint64_t j = 0; j < S_WORDS; j++) {
      if (y == NULL || y[j] != s_written(Y_INDEX, j)) {
        fail("a successor satisfied after Y's release read other bytes than "
             "E's");
        return;
      }
    }
    return;
  }
  const uint64_t *x = (const uint64_t *)depv[0].ptr;
  const uint64_t at[4] = {0u, 1u, X_WORDS / 2u, X_WORDS - 1u};
  for (unsigned int i = 0; i < 4u; i++) {
    if (x == NULL || x[at[i]] != x_written(at[i])) {
      fail("a successor satisfied after X's release read other bytes than "
           "E's");
      return;
    }
  }
}

/* paramv[0]: the successors' range.  depv[0]: X; depv[1 + i]: sibling i;
 * depv[1 + NSIB]: Y; all written. */
static void e_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t range = (arts_guid_t)paramv[0];
  uint64_t *x = (uint64_t *)depv[0].ptr;
  if (x == NULL) {
    fail("E holds X with no pointer");
    return;
  }
  for (uint64_t j = 0; j < X_WORDS; j++) {
    x[j] = x_written(j);
  }
  for (unsigned int i = 0; i <= NSIB; i++) {
    uint64_t *s = (uint64_t *)depv[1u + i].ptr;
    if (s == NULL) {
      fail("E holds a small block with no pointer");
      return;
    }
    for (uint64_t j = 0; j < S_WORDS; j++) {
      s[j] = s_written(i, j);
    }
  }
  arts_db_release(depv[1u + NSIB].guid);
  arts_db_release(depv[0].guid);
  for (unsigned int k = 0; k < NSUCC; k++) {
    arts_edt_satisfy_slot(arts_guid_from_index(range, k), 1, value_of(k),
                          DB_MODE_SCALAR);
  }
  for (unsigned int i = 0; i < NSIB; i++) {
    arts_db_release(depv[1u + i].guid);
  }
}

/* depv[0]: the group of E and the successors; depv[1]: X; depv[2 + i]:
 * sibling i; depv[2 + NSIB]: Y; all read. */
static void final_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  unsigned int ran = 0;
  for (unsigned int k = 0; k < NSUCC; k++) {
    unsigned int r = atomic_load_explicit(&g_runs[k], memory_order_relaxed);
    ran += r == 1u;
  }
  if (ran != NSUCC) {
    printf("edt_parked_run_long: %u of %u successors ran once\n", ran, NSUCC);
    fail("not every successor ran once");
  }
  const uint64_t *x = (const uint64_t *)depv[1].ptr;
  for (uint64_t j = 0; x != NULL && j < X_WORDS; j++) {
    if (x[j] != x_written(j)) {
      fail("X does not hold E's bytes after E's group");
      break;
    }
  }
  for (unsigned int i = 0; i <= NSIB; i++) {
    const uint64_t *s = (const uint64_t *)depv[2u + i].ptr;
    for (uint64_t j = 0; j < S_WORDS; j++) {
      if (s == NULL || s[j] != s_written(i, j)) {
        fail("a sibling or Y does not hold E's bytes after E's group");
        i = NSIB;
        break;
      }
    }
  }
  if (arts_test_status() == 0) {
    printf("PASS: edt_parked_run_long %u successors ran once after the "
           "releases of Y and X; X, Y and %u siblings hold E's bytes\n",
           NSUCC, NSIB);
  }
  arts_shutdown();
}

static arts_guid_t make_block(unsigned int words, uint64_t (*fill)(uint64_t),
                              unsigned int sib) {
  void *p = NULL;
  arts_guid_t g =
      arts_db_create(&p, words * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  uint64_t *w = (uint64_t *)p;
  for (uint64_t j = 0; w != NULL && j < words; j++) {
    w[j] = fill != NULL ? fill(j) : s_before(sib, j);
  }
  arts_db_release(g);
  return g;
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int writer = arts_get_total_ranks() > 1u ? 1u : 0u;
  arts_guid_t x = make_block(X_WORDS, x_before, 0u);
  /* The siblings, then Y. */
  arts_guid_t sib[NSIB + 1u];
  for (unsigned int i = 0; i <= NSIB; i++) {
    sib[i] = make_block(S_WORDS, NULL, i);
  }
  arts_guid_t y = sib[Y_INDEX];
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);

  arts_guid_t range = arts_guid_reserve_range(ARTS_GUID_EDT, NSUCC, 0);
  for (unsigned int k = 0; k < NSUCC; k++) {
    uint64_t pk = k;
    bool odd = (k & 1u) != 0u;
    arts_guid_t s = arts_edt_create(
        successor, 1, &pk, 2, NULL,
        &(arts_edt_hint_t){.rank = odd ? writer : 0u,
                           .group = group,
                           .guid = arts_guid_from_index(range, k),
                           .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(odd ? y : x, s, 0, DB_MODE_RO);
  }

  uint64_t pr = (uint64_t)range;
  arts_guid_t e = arts_edt_create(
      e_body, 1, &pr, 2u + NSIB, NULL,
      &(arts_edt_hint_t){
          .rank = writer, .group = group, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(x, e, 0, DB_MODE_RW);
  for (unsigned int i = 0; i <= NSIB; i++) {
    arts_add_dependence(sib[i], e, 1u + i, DB_MODE_RW);
  }

  arts_guid_t fin = arts_edt_create(
      final_body, 0, NULL, 3u + NSIB, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = 0}); /* reads rank 0's g_runs */
  arts_add_dependence(group, fin, 0, DB_MODE_SCALAR);
  arts_add_dependence(x, fin, 1, DB_MODE_RO);
  for (unsigned int i = 0; i <= NSIB; i++) {
    arts_add_dependence(sib[i], fin, 2u + i, DB_MODE_RO);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
