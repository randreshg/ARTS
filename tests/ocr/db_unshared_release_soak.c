/* SPDX-License-Identifier: Apache-2.0
 *
 * Writers of one block stay on the rank that holds its write right, most of
 * their releases with no copy of the block on any other rank, while readers on
 * the other ranks are served at any point of those releases.  Each round is a
 * fresh block X and two chains of writer EDTs on one rank, unordered with each
 * other, each chain storing its own half of X.  Step s of a chain stores s in
 * every byte of its half and lets the write out by an arts_db_release, an
 * arts_db_publish (then writing the same bytes under the kept hold) or an
 * arts_db_downgrade_release, in turn; at some steps it then starts a reader on
 * another rank, and it always starts the next step.  A reader is ordered after
 * its step and with no later one, so each byte it reads of the chain's half is
 * its step's or a later step's.  It races with the later steps on purpose, so
 * the program views every word as _Atomic(uint64_t), relaxed after the
 * creation, and judges by bytes: a word mixed from written values is one the
 * oracle accepts.
 *
 * Each round's EDTs form a group; the next round starts once the group fired
 * and the previous round's starter completed, and the last starter ends the
 * run, so the end follows every EDT's completion.
 *
 * Argument: the number of rounds.
 */
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"

#define NAME "db_unshared_release_soak"
#define WORDS 16u
#define HALF (WORDS / 2u)
#define STEPS 200u /* below 256: a step is a byte */

static uint64_t g_rounds = 12u;

static uint64_t bytes_of(uint64_t s) { return s * 0x0101010101010101ull; }

static uint64_t word_at(const void *p, uint64_t j) {
  return atomic_load_explicit(&((_Atomic(uint64_t) *)p)[j],
                              memory_order_relaxed);
}

static void write_half(void *p, uint64_t chain, uint64_t s) {
  for (unsigned int j = 0; j < HALF; j++) {
    atomic_store_explicit(&((_Atomic(uint64_t) *)p)[chain * HALF + j],
                          bytes_of(s), memory_order_relaxed);
  }
}

static arts_edt_hint_t member(unsigned int rank, arts_guid_t group) {
  return (arts_edt_hint_t){
      .rank = rank, .group = group, .worker = ARTS_HINT_ANY_WORKER};
}

/* paramv: the round, the chain, the step.  depv[0]: X, read. */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t chain = paramv[1], s = paramv[2];
  for (unsigned int j = 0; j < HALF; j++) {
    uint64_t w = word_at(depv[0].ptr, chain * HALF + j);
    for (unsigned int b = 0; b < 8u; b++) {
      if (((w >> (8u * b)) & 0xffu) < s) {
        printf("FAIL: " NAME " round %llu: a reader on rank %u after step %llu "
               "of chain %llu read word %u = %#llx\n",
               (unsigned long long)paramv[0], arts_get_current_rank(),
               (unsigned long long)s, (unsigned long long)chain, j,
               (unsigned long long)w);
        arts_test_fail();
        return;
      }
    }
  }
}

/* paramv: the round, the chain, the step, X.  depv[0]: X, written.  What it
 * creates joins its own group. */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t chain = paramv[1], s = paramv[2];
  arts_guid_t x = (arts_guid_t)paramv[3];
  unsigned int me = arts_get_current_rank(), n = arts_get_total_ranks();
  write_half(depv[0].ptr, chain, s);
  switch ((s + chain) % 3u) {
  case 0:
    arts_db_release(x);
    break;
  case 1:
    arts_db_publish(x);
    write_half(depv[0].ptr, chain, s);
    break;
  default:
    arts_db_downgrade_release(x);
    break;
  }
  if (s % 7u == 0u || s % 7u == 3u) {
    arts_edt_hint_t h = member(
        (me + 1u + (unsigned int)((s + chain) % (n - 1u))) % n, NULL_GUID);
    arts_guid_t r = arts_edt_create(reader, 3, paramv, 1u, NULL, &h);
    arts_add_dependence(x, r, 0, DB_MODE_RO);
  }
  if (s < STEPS) {
    uint64_t p[4] = {paramv[0], chain, s + 1u, paramv[3]};
    arts_edt_hint_t h = member(me, NULL_GUID);
    arts_guid_t w = arts_edt_create(writer, 4, p, 1u, NULL, &h);
    arts_add_dependence(x, w, 0, DB_MODE_RW);
  }
}

/* Round r's starter, on rank 0.  paramv: the round, its own completion event,
 * the previous round's block.  depv: the previous round's group and
 * starter. */
static void start(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t r = paramv[0];
  if ((arts_guid_t)paramv[2] != NULL_GUID) {
    arts_db_destroy((arts_guid_t)paramv[2]);
  }
  if (r == g_rounds) {
    if (arts_test_status() == 0) {
      printf("PASS: " NAME " %llu rounds\n", (unsigned long long)g_rounds);
    }
    arts_shutdown();
    return;
  }
  unsigned int n = arts_get_total_ranks();
  void *p = NULL;
  arts_guid_t x =
      arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  memset(p, 0, WORDS * sizeof(uint64_t));
  arts_db_release(x);
  arts_guid_t group = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  arts_guid_t done = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  uint64_t np[3] = {r + 1u, (uint64_t)done, (uint64_t)x};
  arts_guid_t next = arts_edt_create(
      start, 3, np, 2u, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .completion_event = done, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, next, 0, DB_MODE_SCALAR);
  arts_add_dependence((arts_guid_t)paramv[1], next, 1, DB_MODE_SCALAR);
  /* The writers' rank: the block's home and the others in turn. */
  arts_edt_hint_t h = member((unsigned int)(r % n), group);
  for (uint64_t chain = 0; chain < 2u; chain++) {
    uint64_t wp[4] = {r, chain, 1u, (uint64_t)x};
    arts_guid_t w = arts_edt_create(writer, 4, wp, 1u, NULL, &h);
    arts_add_dependence(x, w, 0, DB_MODE_RW);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() < 2u) {
    printf("FAIL: " NAME ": needs two ranks or more\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  uint64_t p[3] = {0u, (uint64_t)arts_event_create(&ARTS_EVENT_HINT_LATCH(1)),
                   (uint64_t)NULL_GUID};
  arts_edt_create(start, 3, p, 0u, NULL,
                  &(arts_edt_hint_t){.rank = 0,
                                     .completion_event = (arts_guid_t)p[1],
                                     .worker = ARTS_HINT_ANY_WORKER});
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_rounds = strtoull(argv[1], NULL, 10);
  }
  if (g_rounds == 0u) {
    printf("FAIL: " NAME ": give <rounds>\n");
    return 1;
  }
  return arts_rt(argc, argv);
}
