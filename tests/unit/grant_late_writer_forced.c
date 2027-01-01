/* SPDX-License-Identifier: Apache-2.0
 *
 * A late writer served in its own acquire frame on the real engine
 * (whitebox: arts_db_grant_step_hook).  A writer whose fast path refused
 * before its rank's grant arrived parks after that grant's drain took the
 * stack; it wins the write axis, re-tests the word, finds the grant its rank
 * holds and wakes its own waiter in its own frame, through the acquire
 * engine's same-thread branch, so its walk goes on to its next dependence.
 *
 * Rank 0 creates X (homed there), writes a marker and a zero count, and
 * releases it.  On rank 1 a set-up EDT creates Y (homed on rank 1, so a walk
 * visits it after X: a name's rank field is its top bits), an observer and a
 * launcher.  The launcher readies W2, a writer of X and Y, in its own body,
 * so W2's walk runs on the launcher's worker: X's fast path refuses rank 1's
 * word (a first touch), and the hook holds that first REFUSED of X until
 * rank 1's TAKEN for X has fired.  The observer, seeing the REFUSED, creates
 * W1, a writer of X: its fast path refuses too, and W1 parks, wins the axis,
 * finds no grant (UNSERVED) and asks (ASKED).  The grant's drain takes W1
 * alone (TAKEN, chain 1).  W2's hold
 * opens: it pushes, wins the axis, re-tests a positive word, takes a stack
 * holding its own waiter alone (SERVED, 1) and wakes it in its own frame;
 * its walk goes on to Y, a fast-path turn, and W2 runs.  W1's body waits
 * until SERVED was recorded, so its hold stays on rank 1's word through W2's
 * re-test on every cell (nothing else would keep it under PURGE).  The two
 * bodies then take turns on X's count through flags of rank 1, so no copy of
 * the payload a release makes meets a write of the other.
 *
 * Pass: every hold opened on its condition (a hold that ends by its bound
 * fails the run, as does a first REFUSED of X off the launcher's worker);
 * rank 1 recorded exactly the steps REFUSED (W2, on the launcher's worker),
 * REFUSED (W1), UNSERVED, ASKED, TAKEN (1), SERVED (1) on X; rank 0 one: NOTED,
 * its own home's order for rank 1, or, where a rank hands the right back at its
 * idle edge (PURGE), the ACCEPTED of rank 1's hand-back; W2 read the marker
 * shipped from rank 0 and wrote Y; rank 0's verifier reads X's count of 2, the
 * marker and Y's word.  The registration adds each rank's write requests from
 * its counter record where the tree captures them, and the teardown walk's
 * markers.
 *
 * GRANT_LATE_WRITER_HOLD_MS bounds each hold and wait.
 */
#include <pthread.h>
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

#define NAME "grant_late_writer_forced"
#define MARKER 0x6c6174652d777269ull
#define Y_WORD 0x795f776f72647321ull

static long g_hold_ms;

static long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void nap(void) {
  struct timespec ts = {0, 50000L};
  (void)nanosleep(&ts, NULL);
}

/* Waits until *flag is set, at most the bound; false when the bound ended
 * it. */
static bool wait_set(_Atomic(int) *flag) {
  long deadline = now_ms() + g_hold_ms;
  while (!atomic_load_explicit(flag, memory_order_acquire)) {
    if (now_ms() > deadline) {
      return false;
    }
    nap();
  }
  return true;
}

/* ---- the hook: this process's steps on X ---- */

/* X's name on this process, stored before any step can name it. */
static _Atomic(arts_guid_t) g_x;

#define LOG_MAX 16
static _Atomic(unsigned int) g_nsteps;
static _Atomic(unsigned int) g_step[LOG_MAX];
static _Atomic(uint64_t) g_value[LOG_MAX];
static _Atomic(int) g_by_launcher[LOG_MAX];
static _Atomic(int) g_logged[LOG_MAX];
static _Atomic(unsigned int) g_refusals;
static _Atomic(int) g_taken, g_served;
static _Atomic(int) g_hold_ran_out, g_hold_off_launcher;

/* The launcher's worker, published by g_launcher_set before W2 is ready. */
static pthread_t g_launcher;
static _Atomic(int) g_launcher_set;

/* W1's and W2's turns on X's count, in that order. */
static _Atomic(int) g_w1_wrote, g_w2_wrote;

static void step_hook(arts_guid_t db, unsigned int step, uint64_t value) {
  if (step == ARTS_DB_GRANT_STEP_REMOTE_FRONT) {
    return; /* the home's look before a grant to another rank */
  }
  arts_guid_t x = atomic_load_explicit(&g_x, memory_order_acquire);
  if (x == NULL_GUID || db != x) {
    return;
  }
  bool launcher = atomic_load_explicit(&g_launcher_set, memory_order_acquire) &&
                  pthread_equal(pthread_self(), g_launcher);
  unsigned int k =
      atomic_fetch_add_explicit(&g_nsteps, 1u, memory_order_acq_rel);
  if (k < LOG_MAX) {
    atomic_store_explicit(&g_step[k], step, memory_order_relaxed);
    atomic_store_explicit(&g_value[k], value, memory_order_relaxed);
    atomic_store_explicit(&g_by_launcher[k], launcher, memory_order_relaxed);
    atomic_store_explicit(&g_logged[k], 1, memory_order_release);
  }
  switch (step) {
  case ARTS_DB_GRANT_STEP_REFUSED:
    if (atomic_fetch_add_explicit(&g_refusals, 1u, memory_order_acq_rel) !=
        0u) {
      return;
    }
    if (!launcher) {
      atomic_store_explicit(&g_hold_off_launcher, 1, memory_order_release);
      return;
    }
    if (!wait_set(&g_taken)) {
      atomic_store_explicit(&g_hold_ran_out, 1, memory_order_release);
    }
    return;
  case ARTS_DB_GRANT_STEP_TAKEN:
    atomic_store_explicit(&g_taken, 1, memory_order_release);
    return;
  case ARTS_DB_GRANT_STEP_SERVED:
    atomic_store_explicit(&g_served, 1, memory_order_release);
    return;
  default:
    return;
  }
}

/* A failure is flushed at once: a run whose writer never runs ends by the
 * test's TIMEOUT, which keeps no buffered output. */
static void failed(const char *what) {
  printf("FAIL: " NAME " rank %u: %s\n", arts_get_current_rank(), what);
  fflush(stdout);
  arts_test_fail();
}

/* Rank 1's steps on X: REFUSED (the launcher's worker), REFUSED (another
 * thread), UNSERVED and ASKED (that thread), TAKEN with a chain of 1, SERVED
 * of 1 (the launcher's worker), and nothing else. */
#define RANK1_STEPS 6u
static bool steps_in_order(void) {
  static const unsigned int want[RANK1_STEPS] = {
      ARTS_DB_GRANT_STEP_REFUSED,  ARTS_DB_GRANT_STEP_REFUSED,
      ARTS_DB_GRANT_STEP_UNSERVED, ARTS_DB_GRANT_STEP_ASKED,
      ARTS_DB_GRANT_STEP_TAKEN,    ARTS_DB_GRANT_STEP_SERVED};
  static const uint64_t value[RANK1_STEPS] = {0u, 0u, 0u, 0u, 1u, 1u};
  static const int by_launcher[RANK1_STEPS] = {1, 0, 0, 0, 0, 1};
  unsigned int n = atomic_load_explicit(&g_nsteps, memory_order_acquire);
  bool ok = n == RANK1_STEPS;
  for (unsigned int k = 0; ok && k < RANK1_STEPS; k++) {
    ok = atomic_load_explicit(&g_logged[k], memory_order_acquire) &&
         atomic_load_explicit(&g_step[k], memory_order_relaxed) == want[k] &&
         atomic_load_explicit(&g_value[k], memory_order_relaxed) == value[k] &&
         atomic_load_explicit(&g_by_launcher[k], memory_order_relaxed) ==
             by_launcher[k];
  }
  if (!ok) {
    printf("FAIL: " NAME " rank 1: %u step(s) on X:", n);
    for (unsigned int k = 0; k < n && k < LOG_MAX; k++) {
      printf(" %u(%llu%s)",
             atomic_load_explicit(&g_step[k], memory_order_relaxed),
             (unsigned long long)atomic_load_explicit(&g_value[k],
                                                      memory_order_relaxed),
             atomic_load_explicit(&g_by_launcher[k], memory_order_relaxed)
                 ? ",launcher"
                 : "");
    }
    printf("; expected REFUSED(launcher) REFUSED UNSERVED ASKED TAKEN(1) "
           "SERVED(1,launcher)\n");
    fflush(stdout);
    arts_test_fail();
  }
  return ok;
}

/* ---- the EDTs ---- */

/* depv: X (RW).  Its hold stays until W2's frame served, then it takes its
 * turn on the count before W2. */
static void w1_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  uint64_t *xv = (uint64_t *)depv[0].ptr;
  if (!wait_set(&g_served)) {
    failed("W1's hold ended by its bound before the late writer's serve");
  }
  if (xv == NULL) {
    failed("W1 got no pointer to X");
  } else {
    xv[1] += 1u;
  }
  atomic_store_explicit(&g_w1_wrote, 1, memory_order_release);
  if (!wait_set(&g_w2_wrote)) {
    failed("W1's wait for the late writer's turn ended by its bound");
  }
  if (atomic_load_explicit(&g_nsteps, memory_order_acquire) != RANK1_STEPS) {
    failed("a step on X followed the late writer's serve");
  }
}

/* depv: X (RW), Y (RW): the late writer, run once its walk passed both. */
static void w2_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  uint64_t *xv = (uint64_t *)depv[0].ptr;
  uint64_t *yv = (uint64_t *)depv[1].ptr;
  if (atomic_load_explicit(&g_hold_off_launcher, memory_order_acquire)) {
    failed("the first REFUSED of X arrived off the launcher's worker");
  }
  if (atomic_load_explicit(&g_hold_ran_out, memory_order_acquire)) {
    failed("the late writer's hold ended by its bound before TAKEN");
  }
  bool order = steps_in_order();
  if (xv == NULL || yv == NULL) {
    failed("the late writer got no pointer to X or Y");
  } else if (xv[0] != MARKER) {
    failed("the late writer did not read the marker rank 0 wrote");
  }
  if (!wait_set(&g_w1_wrote)) {
    failed("the late writer's wait for W1's turn ended by its bound");
  }
  if (xv != NULL && yv != NULL) {
    xv[1] += 1u;
    *yv = Y_WORD;
  }
  if (order) {
    printf(NAME " rank 1: REFUSED (the late writer) REFUSED UNSERVED ASKED "
                "TAKEN (1) SERVED (1)\n");
  }
  atomic_store_explicit(&g_w2_wrote, 1, memory_order_release);
}

/* paramv: X, Y.  Readies W2 in its own body. */
static void launcher_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  g_launcher = pthread_self();
  atomic_store_explicit(&g_launcher_set, 1, memory_order_release);
  arts_guid_t w2 =
      arts_edt_create(w2_edt, 0, NULL, 2, NULL,
                      &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)paramv[0], w2, 0, DB_MODE_RW);
  arts_add_dependence((arts_guid_t)paramv[1], w2, 1, DB_MODE_RW);
}

/* paramv: X, the time it started.  Re-creates itself until X's first
 * REFUSED was recorded, then creates W1. */
static void observer_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  if (atomic_load_explicit(&g_refusals, memory_order_acquire) == 0u) {
    if (now_ms() - (long)paramv[1] > g_hold_ms) {
      failed("the late writer's fast path never refused X");
      return;
    }
    (void)arts_edt_create(observer_edt, paramc, paramv, 0, NULL,
                          &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                             .worker = ARTS_HINT_ANY_WORKER});
    return;
  }
  arts_guid_t w1 =
      arts_edt_create(w1_edt, 0, NULL, 1, NULL,
                      &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)paramv[0], w1, 0, DB_MODE_RW);
}

/* paramv: X, the verifier.  On rank 1, in the writers' group. */
static void setup_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t x = (arts_guid_t)paramv[0];
  atomic_store_explicit(&g_x, x, memory_order_release);
  unsigned int me = arts_get_current_rank();
  void *addr = NULL;
  arts_guid_t y =
      arts_db_create(&addr, sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = me});
  *(uint64_t *)addr = 0u;
  arts_db_release(y);
  if (y <= x) {
    failed("Y's name does not follow X's, so a walk would not visit X first");
  }
  arts_add_dependence(y, (arts_guid_t)paramv[1], 2, DB_MODE_RO);
  uint64_t op[2] = {(uint64_t)x, (uint64_t)now_ms()};
  (void)arts_edt_create(
      observer_edt, 2, op, 0, NULL,
      &(arts_edt_hint_t){.rank = me, .worker = ARTS_HINT_ANY_WORKER});
  uint64_t lp[2] = {(uint64_t)x, (uint64_t)y};
  (void)arts_edt_create(
      launcher_edt, 2, lp, 0, NULL,
      &(arts_edt_hint_t){.rank = me, .worker = ARTS_HINT_ANY_WORKER});
}

/* depv: X (RO), the writers' group, Y (RO).  On rank 0, after every EDT of
 * rank 1 completed. */
static void verify_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  const uint64_t *xv = (const uint64_t *)depv[0].ptr;
  const uint64_t *yv = (const uint64_t *)depv[2].ptr;
  /* Rank 0's steps on X: the home's order to hand X on to rank 1, or under
   * PURGE the acceptance of rank 1's hand-back, which completed before rank
   * 1's last release did. */
  const unsigned int want0 = 1u;
#ifdef ARTS_RETENTION_PURGE
  const unsigned int step0 = ARTS_DB_GRANT_STEP_ACCEPTED;
#else
  const unsigned int step0 = ARTS_DB_GRANT_STEP_NOTED;
#endif
  unsigned int n0 = atomic_load_explicit(&g_nsteps, memory_order_acquire);
  bool steps0 = n0 == want0;
  for (unsigned int k = 0; steps0 && k < want0; k++) {
    steps0 = atomic_load_explicit(&g_logged[k], memory_order_acquire) &&
             atomic_load_explicit(&g_step[k], memory_order_relaxed) == step0;
  }
  bool ok = xv != NULL && yv != NULL && xv[0] == MARKER && xv[1] == 2u &&
            *yv == Y_WORD && steps0;
  if (ok) {
    printf("PASS: " NAME " count=2\n");
  } else {
    printf("FAIL: " NAME " rank 0: marker %s, count %llu (expected 2), Y %s, "
           "%u step(s) on X on rank 0 (expected %u%s)\n",
           xv != NULL && xv[0] == MARKER ? "kept" : "lost",
           xv != NULL ? (unsigned long long)xv[1] : 0ull,
           yv != NULL && *yv == Y_WORD ? "written" : "not written", n0, want0,
           step0 == ARTS_DB_GRANT_STEP_ACCEPTED ? ", ACCEPTED" : ", NOTED");
    arts_test_fail();
  }
}

static void shutdown_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u) {
    failed("needs exactly two ranks");
    arts_shutdown();
    return;
  }
  void *addr = NULL;
  arts_guid_t x =
      arts_db_create(&addr, 2u * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  atomic_store_explicit(&g_x, x, memory_order_release);
  ((uint64_t *)addr)[0] = MARKER;
  ((uint64_t *)addr)[1] = 0u;
  arts_db_release(x);

  /* The writers' group (every EDT rank 1 runs) and the verifier's. */
  arts_event_hint_t wh = ARTS_EVENT_HINT_LATCH(1);
  wh.auto_destroy = true;
  arts_guid_t writers = arts_event_create(&wh);
  arts_event_hint_t vh = ARTS_EVENT_HINT_LATCH(1);
  vh.auto_destroy = true;
  arts_guid_t verified = arts_event_create(&vh);

  arts_guid_t shut = arts_edt_create(
      shutdown_edt, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(verified, shut, 0, DB_MODE_SCALAR);
  arts_guid_t ver = arts_edt_create(
      verify_edt, 0, NULL, 3, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .group = verified, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(x, ver, 0, DB_MODE_RO);
  arts_add_dependence(writers, ver, 1, DB_MODE_SCALAR);
  uint64_t sp[2] = {(uint64_t)x, (uint64_t)ver};
  (void)arts_edt_create(setup_edt, 2, sp, 0, NULL,
                        &(arts_edt_hint_t){.rank = 1,
                                           .group = writers,
                                           .worker = ARTS_HINT_ANY_WORKER});
  arts_event_satisfy_slot(writers, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(verified, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  const char *h = getenv("GRANT_LATE_WRITER_HOLD_MS");
  g_hold_ms = h != NULL ? strtol(h, NULL, 10) : 0L;
  if (g_hold_ms <= 0L) {
    printf("FAIL: " NAME " give GRANT_LATE_WRITER_HOLD_MS=<ms>\n");
    return 1;
  }
  arts_db_grant_step_hook = step_hook;
  return arts_rt(argc, argv);
}
