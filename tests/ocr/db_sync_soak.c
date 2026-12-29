/* SPDX-License-Identifier: Apache-2.0
 *
 * Counters in one block announced through words of another, by EDTs that share
 * a rank's write turns, over several ranks.
 *
 * D and F hold one word per writer.  In each round every rank runs a group of
 * writers that hold both blocks for writing.  A writer raises its word of D,
 * publishes D, and raises its word of F, by a store or an update, with
 * arts_db_sync_before_store() before it; between, it reads the others' words of
 * F, calls arts_db_sync_after_load(), and starts a checker on some rank with
 * the values it read.  Takers on every rank hold F alone, read it the same way
 * and start checkers too: F's write right reaches them from another rank.  A
 * checker reads D and must find each writer's word at or above the value of F
 * its starter read: a storer's publication, and whatever the storer had learned
 * itself, comes before what the reader of its flag starts.  Some writers give F
 * up in their body.
 *
 * A word of D is written by its writer while checkers read it: both view it as
 * an atomic.
 *
 * Arguments: rounds.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"

#define HNAME "db_sync_soak"
#define PER_RANK 3u
#define MAX_WRITERS 12u
#define STEPS 6u

static uint64_t g_rounds = 40u;

typedef _Atomic(uint64_t) word_t;

#define EDT(name)                                                              \
  static void name(uint32_t paramc, const uint64_t *paramv, uint32_t depc,     \
                   arts_edt_dep_t depv[])
#define UNUSED()                                                               \
  do {                                                                         \
    (void)paramc;                                                              \
    (void)paramv;                                                              \
    (void)depc;                                                                \
    (void)depv;                                                                \
  } while (0)

static unsigned int writers(void) { return arts_get_total_ranks() * PER_RANK; }

/* paramv: what the starter read of F.  depv[0]: D, read. */
EDT(checker) {
  UNUSED();
  word_t *d = (word_t *)depv[0].ptr;
  for (unsigned int i = 0; i < writers(); i++) {
    uint64_t have = atomic_load_explicit(&d[i], memory_order_relaxed);
    if (have < paramv[i]) {
      printf("FAIL: " HNAME ": rank %u reads %llu of writer %u, announced "
             "%llu\n",
             arts_get_current_rank(), (unsigned long long)have, i,
             (unsigned long long)paramv[i]);
      arts_test_fail();
    }
  }
}

static void look(word_t *f, arts_guid_t d, unsigned int to) {
  uint64_t seen[MAX_WRITERS];
  for (unsigned int i = 0; i < writers(); i++) {
    seen[i] = atomic_load_explicit(&f[i], memory_order_acquire);
  }
  arts_db_sync_after_load();
  arts_guid_t c =
      arts_edt_create(checker, writers(), seen, 1u, NULL,
                      &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                         .rank = to % arts_get_total_ranks(),
                                         .group = arts_current_group()});
  arts_add_dependence(d, c, 0, DB_MODE_RO);
}

/* paramv: the writer, the round.  depv: D and F, written. */
EDT(writer) {
  UNUSED();
  unsigned int me = (unsigned int)paramv[0];
  uint64_t round = paramv[1];
  arts_guid_t d = depv[0].guid;
  arts_guid_t fg = depv[1].guid;
  word_t *dp = (word_t *)depv[0].ptr;
  word_t *f = (word_t *)depv[1].ptr;
  for (uint64_t k = 1u; k <= STEPS; k++) {
    uint64_t v = round * STEPS + k;
    atomic_store_explicit(&dp[me], v, memory_order_relaxed);
    arts_db_publish(d);
    if ((k + me) % 3u == 0u) {
      look(f, d, me + (unsigned int)k);
    }
    arts_db_sync_before_store(fg);
    if ((k & 1u) != 0u) {
      atomic_store_explicit(&f[me], v, memory_order_release);
    } else {
      (void)atomic_fetch_add_explicit(&f[me], 1u, memory_order_acq_rel);
      arts_db_sync_after_load();
    }
    look(f, d, me + (unsigned int)k + 1u);
  }
  if (me % 2u == 0u) {
    arts_db_release(fg);
  }
}

/* paramv: D.  depv[0]: F, written. */
EDT(taker) {
  UNUSED();
  for (unsigned int i = 0; i < arts_get_total_ranks(); i++) {
    look((word_t *)depv[0].ptr, (arts_guid_t)paramv[0], i);
  }
}

/* paramv: D, F, the round. */
EDT(round_edt) {
  UNUSED();
  uint64_t r = paramv[2];
  arts_guid_t d = (arts_guid_t)paramv[0];
  arts_guid_t f = (arts_guid_t)paramv[1];
  if (r == g_rounds) {
    if (arts_test_status() == 0) {
      printf("PASS: " HNAME ": %llu rounds\n", (unsigned long long)g_rounds);
    }
    arts_shutdown();
    return;
  }
  arts_guid_t group = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  uint64_t np[3] = {paramv[0], paramv[1], r + 1u};
  arts_guid_t next = arts_edt_create(
      round_edt, 3, np, 1u, NULL,
      &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER, .rank = 0});
  arts_add_dependence(group, next, 0, DB_MODE_SCALAR);
  for (unsigned int i = 0; i < writers(); i++) {
    uint64_t wp[2] = {i, r};
    arts_guid_t w =
        arts_edt_create(writer, 2, wp, 2u, NULL,
                        &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                           .rank = i / PER_RANK,
                                           .group = group});
    arts_add_dependence(d, w, 0, DB_MODE_RW);
    arts_add_dependence(f, w, 1, DB_MODE_RW);
  }
  for (unsigned int i = 0; i < arts_get_total_ranks(); i++) {
    arts_guid_t t = arts_edt_create(
        taker, 1, paramv, 1u, NULL,
        &(arts_edt_hint_t){
            .worker = ARTS_HINT_ANY_WORKER, .rank = i, .group = group});
    arts_add_dependence(f, t, 0, DB_MODE_RW);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

EDT(setup) {
  UNUSED();
  arts_guid_t b[2];
  for (unsigned int i = 0; i < 2u; i++) {
    void *p = NULL;
    b[i] = arts_db_create(
        &p, MAX_WRITERS * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
        &(arts_db_hint_t){.rank = i % arts_get_total_ranks()});
    memset(p, 0, MAX_WRITERS * sizeof(uint64_t));
    arts_db_release(b[i]);
  }
  uint64_t np[3] = {(uint64_t)b[0], (uint64_t)b[1], 0u};
  arts_guid_t first = arts_edt_create(
      round_edt, 3, np, 1u, NULL,
      &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER, .rank = 0});
  arts_add_dependence((arts_guid_t)paramv[0], first, 0, DB_MODE_SCALAR);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  UNUSED();
  if (writers() > MAX_WRITERS) {
    printf("FAIL: " HNAME ": too many ranks\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_guid_t done = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  uint64_t sp = (uint64_t)done;
  arts_edt_create(setup, 1, &sp, 0u, NULL,
                  &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                     .rank = 0,
                                     .completion_event = done});
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_rounds = strtoull(argv[1], NULL, 10);
  }
  return arts_rt(argc, argv);
}
