/* SPDX-License-Identifier: Apache-2.0
 *
 * The PURGE home's writer served by its own request after an accepted
 * hand-back, on the real engine (whitebox: arts_db_grant_step_hook).  A home
 * writer refused while another rank holds the right parks, wins the write
 * axis and re-tests the word, which still possesses nothing; before it
 * commits its request the other rank's hand-back is accepted.  The request,
 * decided on 0 and committed on a word that possesses, runs inline at the
 * home, and the tail serves it from its queue's front, which wakes the
 * writer's own waiter inside the writer's own acquisition through the acquire
 * engine's same-thread branch: its walk goes on to its next dependence.
 *
 * Rank 0 creates X and Y (both homed there, Y of a larger size class, so a
 * walk visits it after X) and releases them.  A set-up EDT on rank 1 readies
 * R1, a writer of X there, which asks for the right and is granted it; its body
 * writes X and readies, on rank 0, a launcher, then waits, bounded, until a
 * flag of its own rank is set.  The launcher readies W, a writer of X and Y, in
 * its own body, so W's walk runs on the launcher's worker: X's fast path
 * refuses the home's word (rank 1 possesses the right), W pushes, wins the axis
 * and its re-test refuses: the hook holds that first UNSERVED of X on rank 0
 * until the home has recorded ACCEPTED and the tail that accepted has put the
 * home's serving baton down (ACCEPTED comes before that tail looks at its
 * queue: a request pushed before its put-down is served from that tail's front,
 * on its thread, not by the request's own claim).  An observer on rank 0,
 * seeing the UNSERVED, satisfies an event whose EDT on rank 1 sets R1's flag;
 * R1 ends, and its release hands the right back, which the home accepts
 * (ACCEPTED).  W then commits on the word the acceptance set, ASKED, and its
 * request's tail finds it at the queue's front (OWN_FRONT) and serves its own
 * waiter (TAKEN, chain 1); W's walk goes on to Y,
 * a fast-path turn, and W runs.
 *
 * Pass: every hold opened on its condition (a hold that ends by its bound
 * fails the run, as does a first UNSERVED of X on rank 0 off the launcher's
 * worker); rank 0 recorded exactly REFUSED and UNSERVED (the launcher's
 * worker), ACCEPTED, ASKED, OWN_FRONT and TAKEN (1) (the launcher's worker) on
 * X, and no
 * SERVED; rank 1 exactly REFUSED, UNSERVED, ASKED and TAKEN (1); W read the
 * word R1 wrote; rank 0's verifier reads R1's word, W's count and Y's word.
 * The registration adds each rank's write requests from its counter record
 * where the tree captures them, and the teardown walk's markers.
 *
 * GRANT_HOME_ACCEPT_HOLD_MS bounds each hold and wait.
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
#include "arts/coherence/types.h"
#include "arts/gas/route_table.h"
#include "arts/utils/shared.h"

#define NAME "grant_home_accept_forced"
#define R1_WORD 0x72315f7772697465ull
#define Y_WORD 0x795f776f72647321ull
#define Y_BYTES 4096u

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

/* X's name on this process, stored before any step can name it, and whether
 * this process is X's home rank's. */
static _Atomic(arts_guid_t) g_x;
static _Atomic(int) g_is_home;

#define LOG_MAX 16
static _Atomic(unsigned int) g_nsteps;
static _Atomic(unsigned int) g_step[LOG_MAX];
static _Atomic(uint64_t) g_value[LOG_MAX];
static _Atomic(int) g_by_launcher[LOG_MAX];
static _Atomic(int) g_logged[LOG_MAX];
static _Atomic(unsigned int) g_unserved;
static _Atomic(int) g_accepted;
/* The home's serving baton of X, on rank 0, looked up once X exists. */
static _Atomic(_Atomic(uint64_t) *) g_baton;
static _Atomic(int) g_hold_ran_out, g_hold_off_launcher;

/* The launcher's worker, published by g_launcher_set before W is ready. */
static pthread_t g_launcher;
static _Atomic(int) g_launcher_set;

/* R1's flag, on rank 1. */
static _Atomic(int) g_r1_go;

/* The hand-back's acceptance is over: recorded, and its tail has put the
 * serving baton down. */
static bool acceptance_over(void) {
  _Atomic(uint64_t) *baton =
      atomic_load_explicit(&g_baton, memory_order_acquire);
  return atomic_load_explicit(&g_accepted, memory_order_acquire) &&
         baton != NULL &&
         atomic_load_explicit(baton, memory_order_acquire) == 0u;
}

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
  case ARTS_DB_GRANT_STEP_UNSERVED:
    if (!atomic_load_explicit(&g_is_home, memory_order_acquire) ||
        atomic_fetch_add_explicit(&g_unserved, 1u, memory_order_acq_rel) !=
            0u) {
      return;
    }
    if (!launcher) {
      atomic_store_explicit(&g_hold_off_launcher, 1, memory_order_release);
      return;
    }
    {
      long deadline = now_ms() + g_hold_ms;
      while (!acceptance_over()) {
        if (now_ms() > deadline) {
          atomic_store_explicit(&g_hold_ran_out, 1, memory_order_release);
          return;
        }
        nap();
      }
    }
    return;
  case ARTS_DB_GRANT_STEP_ACCEPTED:
    atomic_store_explicit(&g_accepted, 1, memory_order_release);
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

/* This process's steps on X: exactly n, each the step, value and thread
 * given. */
static bool steps_are(unsigned int n, const unsigned int *want,
                      const uint64_t *value, const int *by_launcher,
                      const char *expected) {
  unsigned int got = atomic_load_explicit(&g_nsteps, memory_order_acquire);
  bool ok = got == n;
  for (unsigned int k = 0; ok && k < n; k++) {
    ok = atomic_load_explicit(&g_logged[k], memory_order_acquire) &&
         atomic_load_explicit(&g_step[k], memory_order_relaxed) == want[k] &&
         atomic_load_explicit(&g_value[k], memory_order_relaxed) == value[k] &&
         atomic_load_explicit(&g_by_launcher[k], memory_order_relaxed) ==
             by_launcher[k];
  }
  if (!ok) {
    printf("FAIL: " NAME " rank %u: %u step(s) on X:", arts_get_current_rank(),
           got);
    for (unsigned int k = 0; k < got && k < LOG_MAX; k++) {
      printf(" %u(%llu%s)",
             atomic_load_explicit(&g_step[k], memory_order_relaxed),
             (unsigned long long)atomic_load_explicit(&g_value[k],
                                                      memory_order_relaxed),
             atomic_load_explicit(&g_by_launcher[k], memory_order_relaxed)
                 ? ",launcher"
                 : "");
    }
    printf("; expected %s\n", expected);
    fflush(stdout);
    arts_test_fail();
  }
  return ok;
}

/* Rank 0: REFUSED and UNSERVED on the launcher's worker, ACCEPTED on the
 * thread that took the hand-back, ASKED, OWN_FRONT and TAKEN (1) on the
 * launcher's worker, the request's tail running inline there; no SERVED. */
#define HOME_STEPS 6u
static bool home_steps(void) {
  static const unsigned int want[HOME_STEPS] = {
      ARTS_DB_GRANT_STEP_REFUSED,   ARTS_DB_GRANT_STEP_UNSERVED,
      ARTS_DB_GRANT_STEP_ACCEPTED,  ARTS_DB_GRANT_STEP_ASKED,
      ARTS_DB_GRANT_STEP_OWN_FRONT, ARTS_DB_GRANT_STEP_TAKEN};
  static const uint64_t value[HOME_STEPS] = {0u, 0u, 0u, 0u, 0u, 1u};
  static const int by_launcher[HOME_STEPS] = {1, 1, 0, 1, 1, 1};
  return steps_are(HOME_STEPS, want, value, by_launcher,
                   "REFUSED(launcher) UNSERVED(launcher) ACCEPTED "
                   "ASKED(launcher) OWN_FRONT(launcher) TAKEN(1,launcher)");
}

/* Rank 1: R1's REFUSED, UNSERVED and ASKED, its grant's TAKEN (1). */
#define AWAY_STEPS 4u
static bool away_steps(void) {
  static const unsigned int want[AWAY_STEPS] = {
      ARTS_DB_GRANT_STEP_REFUSED, ARTS_DB_GRANT_STEP_UNSERVED,
      ARTS_DB_GRANT_STEP_ASKED, ARTS_DB_GRANT_STEP_TAKEN};
  static const uint64_t value[AWAY_STEPS] = {0u, 0u, 0u, 1u};
  static const int by_launcher[AWAY_STEPS] = {0, 0, 0, 0};
  return steps_are(AWAY_STEPS, want, value, by_launcher,
                   "REFUSED UNSERVED ASKED TAKEN(1)");
}

/* ---- the EDTs ---- */

/* depv: X (RW), Y (RW): the home's writer, run once its walk passed both. */
static void w_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  uint64_t *xv = (uint64_t *)depv[0].ptr;
  uint64_t *yv = (uint64_t *)depv[1].ptr;
  if (atomic_load_explicit(&g_hold_off_launcher, memory_order_acquire)) {
    failed("the first UNSERVED of X arrived off the launcher's worker");
  }
  if (atomic_load_explicit(&g_hold_ran_out, memory_order_acquire)) {
    failed("the home writer's hold ended by its bound before the hand-back's "
           "acceptance was over");
  }
  bool order = home_steps();
  if (xv == NULL || yv == NULL) {
    failed("the home writer got no pointer to X or Y");
  } else if (xv[0] != R1_WORD) {
    failed("the home writer did not read the word rank 1's writer wrote");
  } else {
    xv[1] += 1u;
    *yv = Y_WORD;
  }
  if (order) {
    printf(NAME
           " rank 0: REFUSED UNSERVED ACCEPTED ASKED OWN_FRONT TAKEN (1), no "
           "SERVED\n");
  }
}

/* paramv: an event, the time it started.  Re-creates itself until X's first
 * UNSERVED on this rank was recorded, then satisfies the event. */
static void observer_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  if (atomic_load_explicit(&g_unserved, memory_order_acquire) == 0u) {
    if (now_ms() - (long)paramv[1] > g_hold_ms) {
      failed("the home writer's re-test never refused X");
      return;
    }
    (void)arts_edt_create(observer_edt, paramc, paramv, 0, NULL,
                          &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                             .worker = ARTS_HINT_ANY_WORKER});
    return;
  }
  arts_event_satisfy_slot((arts_guid_t)paramv[0], NULL_GUID,
                          ARTS_EVENT_LATCH_DECR_SLOT);
}

/* paramv: X, Y, the event.  On rank 0: readies W in its own body. */
static void launcher_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int me = arts_get_current_rank();
  g_launcher = pthread_self();
  atomic_store_explicit(&g_launcher_set, 1, memory_order_release);
  uint64_t op[2] = {paramv[2], (uint64_t)now_ms()};
  (void)arts_edt_create(
      observer_edt, 2, op, 0, NULL,
      &(arts_edt_hint_t){.rank = me, .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t w = arts_edt_create(
      w_edt, 0, NULL, 2, NULL,
      &(arts_edt_hint_t){.rank = me, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)paramv[0], w, 0, DB_MODE_RW);
  arts_add_dependence((arts_guid_t)paramv[1], w, 1, DB_MODE_RW);
}

/* depv: the event R1's flag waits for.  On rank 1. */
static void setter_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_r1_go, 1, memory_order_release);
}

/* paramv: X, Y, the event.  depv: X (RW).  On rank 1: holds the right until
 * its flag is set. */
static void r1_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)depc;
  uint64_t *xv = (uint64_t *)depv[0].ptr;
  if (xv == NULL) {
    failed("rank 1's writer got no pointer to X");
  } else {
    xv[0] = R1_WORD;
  }
  (void)away_steps();
  (void)arts_edt_create(
      launcher_edt, paramc, paramv, 0, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  if (!wait_set(&g_r1_go)) {
    failed("rank 1's writer's wait for its flag ended by its bound");
  }
  if (atomic_load_explicit(&g_nsteps, memory_order_acquire) != AWAY_STEPS) {
    failed("a step on X followed rank 1's grant");
  }
}

/* paramv: X, Y, the event.  On rank 1, in the writers' group: names X to
 * this rank's hook, then readies R1. */
static void setup_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_x, (arts_guid_t)paramv[0], memory_order_release);
  arts_guid_t r1 =
      arts_edt_create(r1_edt, paramc, paramv, 1, NULL,
                      &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)paramv[0], r1, 0, DB_MODE_RW);
}

/* depv: X (RO), the writers' group, Y (RO).  On rank 0, after every writer
 * completed. */
static void verify_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  const uint64_t *xv = (const uint64_t *)depv[0].ptr;
  const uint64_t *yv = (const uint64_t *)depv[2].ptr;
  unsigned int n0 = atomic_load_explicit(&g_nsteps, memory_order_acquire);
  bool ok = xv != NULL && yv != NULL && xv[0] == R1_WORD && xv[1] == 1u &&
            *yv == Y_WORD && n0 == HOME_STEPS;
  if (ok) {
    printf("PASS: " NAME " count=1\n");
  } else {
    printf("FAIL: " NAME " rank 0: rank 1's word %s, count %llu (expected 1), "
           "Y %s, %u step(s) on X on rank 0 (expected %u)\n",
           xv != NULL && xv[0] == R1_WORD ? "kept" : "lost",
           xv != NULL ? (unsigned long long)xv[1] : 0ull,
           yv != NULL && *yv == Y_WORD ? "written" : "not written", n0,
           HOME_STEPS);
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
  atomic_store_explicit(&g_is_home, 1, memory_order_release);
  void *addr = NULL;
  arts_guid_t x =
      arts_db_create(&addr, 2u * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  atomic_store_explicit(&g_x, x, memory_order_release);
  ((uint64_t *)addr)[0] = 0u;
  ((uint64_t *)addr)[1] = 0u;
  arts_db_release(x);
  /* X lives to the run's end (no destroy), so the home's descriptor does. */
  arts_shared_ptr_t xh = arts_route_table_lookup_db(x);
  struct arts_db_s *xd = (struct arts_db_s *)arts_shared_get(xh);
  if (xd == NULL) {
    failed("X's home descriptor is not installed on its home");
  } else {
    atomic_store_explicit(&g_baton, &xd->grant_baton, memory_order_release);
  }
  arts_shared_release(&xh);
  arts_guid_t y = arts_db_create(&addr, Y_BYTES, ARTS_DB, ARTS_DB_PROP_NONE,
                                 &(arts_db_hint_t){.rank = 0});
  memset(addr, 0, Y_BYTES);
  arts_db_release(y);
  if (y <= x) {
    failed("Y's name does not follow X's, so a walk would not visit X first");
  }

  /* The writers' group (every EDT but the verifier and the end), the
   * verifier's, and the event the observer satisfies. */
  arts_event_hint_t wh = ARTS_EVENT_HINT_LATCH(1);
  wh.auto_destroy = true;
  arts_guid_t writers = arts_event_create(&wh);
  arts_event_hint_t vh = ARTS_EVENT_HINT_LATCH(1);
  vh.auto_destroy = true;
  arts_guid_t verified = arts_event_create(&vh);
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t go = arts_event_create(&gh);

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
  arts_add_dependence(y, ver, 2, DB_MODE_RO);
  arts_guid_t setter = arts_edt_create(
      setter_edt, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){
          .rank = 1, .group = writers, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(go, setter, 0, DB_MODE_SCALAR);
  uint64_t sp[3] = {(uint64_t)x, (uint64_t)y, (uint64_t)go};
  (void)arts_edt_create(setup_edt, 3, sp, 0, NULL,
                        &(arts_edt_hint_t){.rank = 1,
                                           .group = writers,
                                           .worker = ARTS_HINT_ANY_WORKER});
  arts_event_satisfy_slot(writers, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(verified, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  const char *h = getenv("GRANT_HOME_ACCEPT_HOLD_MS");
  g_hold_ms = h != NULL ? strtol(h, NULL, 10) : 0L;
  if (g_hold_ms <= 0L) {
    printf("FAIL: " NAME " give GRANT_HOME_ACCEPT_HOLD_MS=<ms>\n");
    return 1;
  }
  arts_db_grant_step_hook = step_hook;
  return arts_rt(argc, argv);
}
