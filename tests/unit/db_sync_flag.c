/* SPDX-License-Identifier: Apache-2.0
 *
 * A flag in one block announces a datum in another, through an atomic word and
 * the two calls around it (whitebox, through a hook that holds the datum's
 * publication back).
 *
 * D and F are homed on rank 0.  S on rank 1 holds both for writing: it writes
 * D, publishes it, writes it again, publishes again, and, once the hold below
 * began, stores F's word with release order, arts_db_sync_before_store() before
 * it.  D's first publication is held: under INV with the OWNER read source, the
 * INVALIDATE of its round at rank 0's copy; in the cells with the HOME read
 * source, its acknowledgement at rank 1, behind which the second publication
 * waits in S's queue.  So for as long as the hold lasts rank 0 reads an older
 * D.  A watcher on the hook's rank starts the observer O once the hold began.
 * O holds F for writing, reads its word with acquire order, calls
 * arts_db_sync_after_load(), and creates R on rank 0, which reads D.  The hold
 * ends when R ran, or by its bound.
 *
 *   same     O runs on rank 1, in S's write turn of F or the rank's next.
 *   other    O runs on rank 0, so F's write right leaves rank 1 for it.
 *   destroy  S gives D up instead of publishing it a second time, and O, on
 *            rank 1, destroys D in place of creating R.  The destroy must wait
 *            for S's operations: one that overtakes them retires D under the
 *            held message, S's record never closes and the run never ends.
 *
 *   calls    R must read S's last words, and the hold ends by its bound: R's
 *            create (same), or F's release (other), waits for the publications.
 *   control  neither call is made, and R must read older words: what the calls
 *            are for, and that this test can fail.
 *
 * Every EDT of the run is a member of one group, which the check follows; the
 * set-up, the report and the check are outside it.
 *
 * Under same with the calls, O tells the hook's rank when it looked, before its
 * call, and a run in which the hold had already ended by then fails: it tested
 * nothing.
 *
 * Arguments: same|other|destroy, calls|control (destroy: calls), the hold's
 * bound in ms.
 */
#if !defined(ARTS_DEBUG_INJECTION) ||                                          \
    !(defined(ARTS_VALIDITY_INV) ||                                            \
      (defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_HOME)))
#error "the cells where a publication opens a record, with their hooks"
#endif

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/coherence.h"

#define HNAME "db_sync_flag"
#define WORDS 8u

#if defined(ARTS_READ_SOURCE_OWNER)
#define HOLD_RANK 0u
#else
#define HOLD_RANK 1u
#endif

static bool g_other;
static bool g_destroy;
static bool g_calls;
static long g_hold_ms = 300L;

static long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void nap(void) {
  struct timespec ts = {0, 50000L};
  (void)nanosleep(&ts, NULL);
}

static uint64_t tag(unsigned int gen, unsigned int word) {
  return 0xD500000000000000ull | ((uint64_t)gen << 8) | word;
}

/* The hook's rank's words, D's name sent there; relaxed, so that none of them
 * orders what the flag must. */
static _Atomic(arts_guid_t) g_d;
static _Atomic(int) g_holding;
static _Atomic(int) g_r_ran; /* set on the hook's rank */
static _Atomic(int) g_by_r;
static _Atomic(int) g_hold_ended;
static _Atomic(int) g_late_look; /* O looked after the hold */
/* Rank 1's: the hold began. */
static _Atomic(int) g_go;
/* Rank 0's. */
static _Atomic(int) g_gen; /* the generation R read, -1 a mixture */
static _Atomic(int) g_flag_seen;

static int ldi(_Atomic(int) *w) {
  return atomic_load_explicit(w, memory_order_relaxed);
}
static void sti(_Atomic(int) *w, int v) {
  atomic_store_explicit(w, v, memory_order_relaxed);
}

static void bad(const char *what) {
  printf("FAIL: " HNAME ": %s\n", what);
  arts_test_fail();
}

static void hold(arts_guid_t db) {
  if (db != atomic_load_explicit(&g_d, memory_order_relaxed) ||
      atomic_exchange_explicit(&g_holding, 1, memory_order_relaxed) != 0) {
    return;
  }
  long deadline = now_ms() + g_hold_ms;
  while (ldi(&g_r_ran) == 0 && now_ms() <= deadline) {
    nap();
  }
  sti(&g_by_r, ldi(&g_r_ran));
  sti(&g_hold_ended, 1);
}

#if defined(ARTS_READ_SOURCE_OWNER)
static void invalidate_hook(arts_guid_t db) { hold(db); }
#else
static void publish_hook(arts_guid_t db, unsigned int step, uint64_t version,
                         bool flag) {
  (void)version;
  (void)flag;
  if (step == ARTS_DB_PUBLISH_STEP_ACK) {
    hold(db);
  }
}
#endif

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

/* On rank 0, last: judges the run. */
EDT(check) {
  UNUSED();
  /* depv[1]: the hook's rank's report, 1 + (the hold ended by R). */
  uint64_t held = (uint64_t)depv[1].guid & 3u;
  int gen = ldi(&g_gen);
  bool by_r = held == 2u;
  if (held == 0u) {
    bad("the publication was never held");
  }
  if (((uint64_t)depv[1].guid & 4u) != 0u) {
    bad("the observer looked after the hold had ended");
  }
  if (g_destroy) {
    /* The group's end is the verdict: S and O completed. */
  } else if (g_calls) {
    if (gen != 3) {
      printf("generation %d\n", gen);
      bad("the reader the observer started read an old datum");
    }
    if (by_r) {
      bad("the reader ran while the datum's publication was held");
    }
  } else {
    if (gen != 1 && gen != 2) {
      printf("generation %d\n", gen);
      bad("without the calls the reader was to read an old datum");
    }
    if (!by_r) {
      bad("without the calls the reader was to run inside the hold");
    }
  }
  if (arts_test_status() == 0) {
    printf("PASS: " HNAME " %s %s: generation %d\n",
           g_destroy ? "destroy"
           : g_other ? "other"
                     : "same",
           g_calls ? "calls" : "control", gen);
  }
  arts_shutdown();
}

/* On the hook's rank, after the group.  paramv: the check. */
EDT(report) {
  UNUSED();
  uint64_t v = ldi(&g_hold_ended) == 0 ? 0u : 1u + (uint64_t)ldi(&g_by_r);
  v |= ldi(&g_late_look) != 0 ? 4u : 0u;
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 1, (arts_guid_t)v,
                        DB_MODE_SCALAR);
}

/* On the hook's rank: R ran. */
EDT(ran) {
  UNUSED();
  sti(&g_r_ran, 1);
}

/* R, on rank 0.  depv[0]: D, read. */
EDT(reader) {
  UNUSED();
  const uint64_t *d = (const uint64_t *)depv[0].ptr;
  int gen = d == NULL ? -1 : (int)(d[0] >> 8 & 0xffu);
  for (unsigned int j = 0; d != NULL && j < WORDS; j++) {
    if (d[j] != tag((unsigned int)gen, j)) {
      gen = -1;
    }
  }
  sti(&g_gen, gen);
  if (HOLD_RANK == 0u) {
    sti(&g_r_ran, 1);
  } else {
    arts_edt_create(ran, 0, NULL, 0u, NULL,
                    &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                       .rank = HOLD_RANK,
                                       .group = arts_current_group()});
  }
}

/* On the hook's rank: O looks now. */
EDT(looked) {
  UNUSED();
  sti(&g_late_look, ldi(&g_hold_ended));
}

/* O.  paramv: D.  depv[0]: F, written; depv[1]: the watcher's. */
EDT(observer) {
  UNUSED();
  _Atomic(uint64_t) *f = (_Atomic(uint64_t) *)depv[0].ptr;
  /* On S's rank it may look before S stored. */
  long deadline = now_ms() + 40000L;
  uint64_t v;
  while ((v = atomic_load_explicit(f, memory_order_acquire)) == 0u &&
         !g_other && now_ms() < deadline) {
    nap();
  }
  if (g_calls && !g_other) {
    arts_edt_create(looked, 0, NULL, 0u, NULL,
                    &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                       .rank = HOLD_RANK,
                                       .group = arts_current_group()});
  }
  if (g_calls) {
    arts_db_sync_after_load();
  }
  if (v != 1u) {
    bad("the observer was to find the flag set");
  }
  arts_guid_t d = (arts_guid_t)paramv[0];
  if (g_destroy) {
    arts_db_destroy(d);
    return;
  }
  arts_guid_t r =
      arts_edt_create(reader, 0, NULL, 1u, NULL,
                      &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                         .rank = 0,
                                         .group = arts_current_group()});
  arts_add_dependence(d, r, 0, DB_MODE_RO);
}

/* On rank 1: the hold began. */
EDT(go) {
  UNUSED();
  sti(&g_go, 1);
}

/* On the hook's rank.  paramv: O, the deadline on this rank's clock (0: not
 * drawn yet). */
EDT(watcher) {
  UNUSED();
  uint64_t p[2] = {paramv[0], paramv[1]};
  if (p[1] == 0u) {
    p[1] = (uint64_t)now_ms() + 30000u;
  }
  if (ldi(&g_holding) == 0) {
    if ((uint64_t)now_ms() > p[1]) {
      bad("the publication never reached its hold");
    } else {
      nap();
      arts_edt_create(watcher, 2, p, 0u, NULL,
                      &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                         .rank = HOLD_RANK,
                                         .group = arts_current_group()});
      return;
    }
  }
  arts_edt_create(go, 0, NULL, 0u, NULL,
                  &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                     .rank = 1,
                                     .group = arts_current_group()});
  arts_edt_satisfy_slot((arts_guid_t)p[0], 1, NULL_GUID, DB_MODE_SCALAR);
}

static void write_gen(uint64_t *d, unsigned int gen) {
  for (unsigned int j = 0; j < WORDS; j++) {
    d[j] = tag(gen, j);
  }
}

/* S, on rank 1.  depv[0]: D, written; depv[1]: F, written; depv[2]: the hold is
 * armed. */
EDT(storer) {
  UNUSED();
  arts_guid_t d = depv[0].guid;
  arts_guid_t fg = depv[1].guid;
  if (HOLD_RANK == 1u) {
    atomic_store_explicit(&g_d, d, memory_order_relaxed);
  }
  write_gen((uint64_t *)depv[0].ptr, 2u);
  arts_db_publish(d);
  write_gen((uint64_t *)depv[0].ptr, 3u);
  if (g_destroy) {
    arts_db_release(d);
  } else {
    arts_db_publish(d);
  }
  /* What the store lets leave the rank must not sit behind the held message in
   * its thread's batch. */
  long deadline = now_ms() + 40000L;
  while (ldi(&g_go) == 0 && now_ms() < deadline) {
    nap();
  }
  _Atomic(uint64_t) *f = (_Atomic(uint64_t) *)depv[1].ptr;
  if (g_calls) {
    arts_db_sync_before_store(fg);
  }
  atomic_store_explicit(f, 1u, memory_order_release);
}

/* On rank 0: takes a valid copy of D, so that rank 0 can go on reading it.
 * depv[0]: D, read; depv[1]: the first writer's completion. */
EDT(arm) {
  UNUSED();
  const uint64_t *d = (const uint64_t *)depv[0].ptr;
  if (d == NULL || d[0] != tag(1u, 0u)) {
    bad("rank 0 was to read the first writer's words");
  }
  if (HOLD_RANK == 0u) {
    atomic_store_explicit(&g_d, depv[0].guid, memory_order_relaxed);
  }
}

/* On rank 1: takes D's write right there.  depv[0]: D, written. */
EDT(first) {
  UNUSED();
  write_gen((uint64_t *)depv[0].ptr, 1u);
}

static arts_guid_t latch1(void) {
  return arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
}

/* On rank 0. */
EDT(setup) {
  UNUSED();
  void *p = NULL;
  arts_db_hint_t home0 = {.rank = 0};
  arts_guid_t d = arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB,
                                 ARTS_DB_PROP_NONE, &home0);
  memset(p, 0, WORDS * sizeof(uint64_t));
  arts_db_release(d);
  arts_guid_t f = arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB,
                                 ARTS_DB_PROP_NONE, &home0);
  memset(p, 0, WORDS * sizeof(uint64_t));
  arts_db_release(f);

  arts_guid_t group = latch1();
  arts_guid_t first_done = latch1();
  arts_guid_t armed = latch1();
  arts_guid_t chk = arts_edt_create(
      check, 0, NULL, 2u, NULL,
      &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER, .rank = 0});
  uint64_t cp = (uint64_t)chk;
  arts_guid_t rep = arts_edt_create(
      report, 1, &cp, 1u, NULL,
      &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER, .rank = HOLD_RANK});
  arts_add_dependence(group, rep, 0, DB_MODE_SCALAR);
  arts_add_dependence((arts_guid_t)paramv[0], chk, 0, DB_MODE_SCALAR);

  uint64_t dp = (uint64_t)d;
  arts_guid_t o =
      arts_edt_create(observer, 1, &dp, 2u, NULL,
                      &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                         .rank = g_other ? 0u : 1u,
                                         .group = group});
  uint64_t wp[2] = {(uint64_t)o, 0u};
  arts_guid_t w = arts_edt_create(
      watcher, 2, wp, 1u, NULL,
      &(arts_edt_hint_t){
          .worker = ARTS_HINT_ANY_WORKER, .rank = HOLD_RANK, .group = group});
  arts_guid_t s = arts_edt_create(
      storer, 0, NULL, 3u, NULL,
      &(arts_edt_hint_t){
          .worker = ARTS_HINT_ANY_WORKER, .rank = 1, .group = group});
  arts_guid_t a =
      arts_edt_create(arm, 0, NULL, 2u, NULL,
                      &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                         .rank = 0,
                                         .group = group,
                                         .completion_event = armed});
  arts_guid_t w1 =
      arts_edt_create(first, 0, NULL, 1u, NULL,
                      &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                         .rank = 1,
                                         .group = group,
                                         .completion_event = first_done});
  arts_add_dependence(d, w1, 0, DB_MODE_RW);
  arts_add_dependence(d, a, 0, DB_MODE_RO);
  arts_add_dependence(first_done, a, 1, DB_MODE_SCALAR);
  arts_add_dependence(armed, s, 2, DB_MODE_SCALAR);
  arts_add_dependence(armed, w, 0, DB_MODE_SCALAR);
  arts_add_dependence(d, s, 0, DB_MODE_RW);
  arts_add_dependence(f, s, 1, DB_MODE_RW);
  arts_add_dependence(f, o, 0, DB_MODE_RW);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  UNUSED();
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != 0u) {
    bad("needs two ranks, main on rank 0");
    arts_shutdown();
    return;
  }
  uint64_t sd = (uint64_t)latch1();
  arts_edt_create(setup, 1, &sd, 0u, NULL,
                  &(arts_edt_hint_t){.worker = ARTS_HINT_ANY_WORKER,
                                     .rank = 0,
                                     .completion_event = (arts_guid_t)sd});
}

int main(int argc, char **argv) {
  if (argc > 2) {
    g_other = strcmp(argv[1], "other") == 0;
    g_destroy = strcmp(argv[1], "destroy") == 0;
    g_calls = strcmp(argv[2], "calls") == 0;
  }
  if (argc > 3) {
    g_hold_ms = strtol(argv[3], NULL, 10);
  }
  if (argc < 3 || g_hold_ms <= 0L) {
    printf("FAIL: " HNAME
           ": give same|other|destroy calls|control [hold ms]\n");
    return 1;
  }
#if defined(ARTS_READ_SOURCE_OWNER)
  arts_db_inv_invalidate_hook = invalidate_hook;
#else
  arts_db_publish_step_hook = publish_hook;
#endif
  return arts_rt(argc, argv);
}
