/* SPDX-License-Identifier: Apache-2.0
 *
 * A rank reads a block it does not home and then writes it, across
 * migrations of the block's write right, and no reader ordered after a write
 * reads older bytes.  X is homed on rank 0.  Rounds alternate between a
 * writer on rank 0 and, on a rank w other than rank 0 (the ranks in turn), a
 * reader A followed by a writer B, both ordered after the previous round's
 * writer: A must read that writer's words.  A second reader C on rank w is
 * ordered after A and not with B, so it may run before B's acquire, while B's
 * write right is installed on rank w and not yet confirmed, or while B
 * writes: each word it reads is the previous writer's or B's, never older.
 * After each round's writer, a reader on every other rank must read that
 * writer's words.  B and C race on X's words on purpose, so the program views
 * every word as _Atomic(uint64_t) and reads and writes it relaxed after the
 * block's creation; the ordering comes from the events alone.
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

#define WORDS 16u

static uint64_t g_rounds = 48u;

static uint64_t tag(uint64_t r, unsigned int word) {
  return 0x7E00000000000000ull | (r << 8) | word;
}

static void bad(uint64_t r, const char *who, unsigned int word,
                uint64_t got) {
  printf("FAIL: db_read_then_write_owner round %llu: %s on rank %u read word "
         "%u = %#llx\n",
         (unsigned long long)r, who, arts_get_current_rank(), word,
         (unsigned long long)got);
  arts_test_fail();
}

static uint64_t word_at(const void *p, unsigned int j) {
  return atomic_load_explicit(&((_Atomic(uint64_t) *)p)[j],
                              memory_order_relaxed);
}

static void write_all(void *p, uint64_t r) {
  for (unsigned int j = 0; j < WORDS; j++) {
    atomic_store_explicit(&((_Atomic(uint64_t) *)p)[j], tag(r, j),
                          memory_order_relaxed);
  }
}

/* paramv: the round whose words it must read, a name index.  depv[0]: X,
 * read. */
static void reader_exact(uint32_t paramc, const uint64_t *paramv,
                         uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  static const char *const who[] = {"the reader before the write",
                                    "a reader after the write"};
  uint64_t want = paramv[0];
  const void *x = depv[0].ptr;
  for (unsigned int j = 0; j < WORDS; j++) {
    uint64_t got = x != NULL ? word_at(x, j) : 0u;
    if (got != tag(want, j)) {
      bad(want, who[paramv[1] & 1u], j, got);
      return;
    }
  }
}

/* C: paramv: the previous writer's round, B's round.  depv[0]: X, read. */
static void reader_window(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const void *x = depv[0].ptr;
  for (unsigned int j = 0; j < WORDS; j++) {
    uint64_t got = x != NULL ? word_at(x, j) : 0u;
    if (got != tag(paramv[0], j) && got != tag(paramv[1], j)) {
      bad(paramv[1], "the reader beside the write", j, got);
      return;
    }
  }
}

/* A writer.  paramv: its round.  depv[0]: X, written. */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (depv[0].ptr == NULL) {
    bad(paramv[0], "a writer", 0u, 0u);
    return;
  }
  write_all(depv[0].ptr, paramv[0]);
}

static arts_guid_t latch1(void) {
  return arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
}

static void start_round(uint32_t paramc, const uint64_t *paramv,
                        uint32_t depc, arts_edt_dep_t depv[]);

/* The round's readers after its writer, one on every rank but the writer's,
 * members of the group. */
static void readers_after(arts_guid_t x, arts_guid_t done, uint64_t r,
                          unsigned int writer_rank, arts_guid_t group) {
  unsigned int n = arts_get_total_ranks();
  for (unsigned int k = 0; k < n; k++) {
    if (k == writer_rank) {
      continue;
    }
    uint64_t p[2] = {r, 1u};
    arts_guid_t d = arts_edt_create(
        reader_exact, 2, p, 2u, NULL,
        &(arts_edt_hint_t){
            .rank = k, .group = group, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(x, d, 0, DB_MODE_RO);
    arts_add_dependence(done, d, 1, DB_MODE_SCALAR);
  }
}

/* Round r on rank 0.  paramv: X, the round, this starter's completion event.
 * depv: the previous round's group and starter (none for the first). */
static void start_round(uint32_t paramc, const uint64_t *paramv,
                        uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t x = (arts_guid_t)paramv[0];
  uint64_t r = paramv[1];
  arts_guid_t self_done = (arts_guid_t)paramv[2];
  if (r > g_rounds) {
    if (arts_test_status() == 0) {
      printf("PASS: db_read_then_write_owner %llu rounds\n",
             (unsigned long long)g_rounds);
    }
    arts_shutdown();
    return;
  }
  unsigned int n = arts_get_total_ranks();
  arts_guid_t group = latch1();
  arts_guid_t next_done = latch1();
  uint64_t np[3] = {(uint64_t)x, r + 1u, (uint64_t)next_done};
  arts_guid_t next =
      arts_edt_create(start_round, 3, np, 2u, NULL,
                      &(arts_edt_hint_t){.rank = 0,
                                         .completion_event = next_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, next, 0, DB_MODE_SCALAR);
  arts_add_dependence(self_done, next, 1, DB_MODE_SCALAR);
  uint64_t rp = r;
  arts_guid_t wdone = latch1();
  if (r % 2u == 0u) {
    /* rank 0 takes the write right back */
    arts_guid_t h =
        arts_edt_create(writer, 1, &rp, 1u, NULL,
                        &(arts_edt_hint_t){.rank = 0,
                                           .group = group,
                                           .completion_event = wdone,
                                           .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(x, h, 0, DB_MODE_RW);
    readers_after(x, wdone, r, 0u, group);
  } else {
    unsigned int w = 1u + (unsigned int)((r / 2u) % (n - 1u));
    arts_guid_t adone = latch1();
    uint64_t ap[2] = {r - 1u, 0u};
    arts_guid_t a =
        arts_edt_create(reader_exact, 2, ap, 1u, NULL,
                        &(arts_edt_hint_t){.rank = w,
                                           .group = group,
                                           .completion_event = adone,
                                           .worker = ARTS_HINT_ANY_WORKER});
    arts_guid_t b =
        arts_edt_create(writer, 1, &rp, 2u, NULL,
                        &(arts_edt_hint_t){.rank = w,
                                           .group = group,
                                           .completion_event = wdone,
                                           .worker = ARTS_HINT_ANY_WORKER});
    uint64_t cp[2] = {r - 1u, r};
    arts_guid_t c = arts_edt_create(
        reader_window, 2, cp, 2u, NULL,
        &(arts_edt_hint_t){
            .rank = w, .group = group, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(x, a, 0, DB_MODE_RO);
    arts_add_dependence(x, b, 0, DB_MODE_RW);
    arts_add_dependence(adone, b, 1, DB_MODE_SCALAR);
    arts_add_dependence(x, c, 0, DB_MODE_RO);
    arts_add_dependence(adone, c, 1, DB_MODE_SCALAR);
    readers_after(x, wdone, r, w, group);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

/* The set-up on rank 0: X with round 0's words, released at its home before
 * any other rank holds a copy.  paramv: its completion event. */
static void setup(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  void *p = NULL;
  arts_guid_t x =
      arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  for (unsigned int j = 0; j < WORDS; j++) {
    atomic_init(&((_Atomic(uint64_t) *)p)[j], tag(0u, j));
  }
  arts_db_release(x);
  arts_guid_t first_done = latch1();
  uint64_t fp[3] = {(uint64_t)x, 1u, (uint64_t)first_done};
  arts_guid_t first =
      arts_edt_create(start_round, 3, fp, 1u, NULL,
                      &(arts_edt_hint_t){.rank = 0,
                                         .completion_event = first_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)paramv[0], first, 0, DB_MODE_SCALAR);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() < 2u || arts_get_current_rank() != 0u) {
    printf("FAIL: db_read_then_write_owner: needs two ranks, main on rank 0\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  uint64_t sd = (uint64_t)latch1();
  arts_edt_create(setup, 1, &sd, 0u, NULL,
                  &(arts_edt_hint_t){.rank = 0,
                                     .completion_event = (arts_guid_t)sd,
                                     .worker = ARTS_HINT_ANY_WORKER});
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_rounds = strtoull(argv[1], NULL, 10);
  }
  if (g_rounds == 0u) {
    printf("FAIL: db_read_then_write_owner: give <rounds>\n");
    return 1;
  }
  return arts_rt(argc, argv);
}
