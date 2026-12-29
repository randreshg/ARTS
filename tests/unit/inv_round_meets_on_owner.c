/* SPDX-License-Identifier: Apache-2.0
 *
 * Two writers of one block meet on the rank that holds its write grant under
 * INV with the OWNER read source, where each write half joins that rank's
 * invalidation round (whitebox, through the block's reader-list steps).  A
 * round that finds no copy to retire (a write half with an earlier record of
 * its EDT open runs one) finishes on the worker that ran it, and
 * its finish takes the unit of every entry the round took, one entry at a
 * time, including an entry another EDT's write half pushed on the held round:
 * a unit that closes that EDT's record runs the record's continuation and,
 * the EDT's queue being free, the operations it parked behind the record,
 * nested in the finishing worker's release call with the round still held.
 *
 * X is homed on rank 0.  Each round, on a fresh X, a writer on rank 1 takes
 * X's grant and releases it, so its round retires rank 0's copy and empties
 * rank 1's list; once that round's hold is released, E and F on rank 1 hold
 * X for writing in one turn, each writes words of its own (writers sharing a
 * turn are not ordered with each other), releases X and satisfies its
 * successor.  E opens a record of its own on another object before its release
 * and closes it after the checks, so its release claims rank 1's round, though
 * the list is empty, and is held there (ROUND_CLAIMED, on E's worker) until
 * F's release has pushed its entry on the held round (ROUND_PUSHED), F's call
 * has returned and F's EDT has ended, F's satisfy parked behind F's record; F
 * releases only once E's claim fired.  E's round has no target; its finish
 * takes F's unit on E's worker, which closes F's record and runs F's parked
 * satisfy and F's end there, inside E's release.
 *
 * Pass, per round: the hold opened on its condition (a hold that ends by its
 * bound fails the run), F's record was open, owing the round's unit alone,
 * when E's hold opened, closed when E's release returned, with F's queue run
 * to its end; each successor ran once and read its writer's words as written;
 * a checker after every EDT of the round finds rank 1's round idle.  A unit
 * no thread takes leaves F's successor unrun, and the run to its time limit.
 *
 * Every round's EDTs are members of one group, which the round's check
 * follows, and the next round follows the check's completion, so the end
 * follows every EDT's completion.
 *
 * Arguments: rounds, hold bound in ms.
 */
#if !defined(ARTS_VALIDITY_INV) || !defined(ARTS_READ_SOURCE_OWNER) ||         \
    !defined(ARTS_DEBUG_INJECTION)
#error "the invalidation round at the write grant's holder, with its step hook"
#endif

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
#include "arts/coherence/cut.h"
#include "arts/coherence/types.h"
#include "arts/edt.h"
#include "arts/edt_context.h"
#include "arts/edt_queue.h"
#include "arts/gas/route_table.h"
#include "arts/utils/shared.h"

#define HNAME "inv_round_meets_on_owner"
#define WORDS 8u
#define E_WORDS 4u /* E writes words [0, E_WORDS), F the rest */

static uint64_t g_rounds = 21u;
static long g_hold_ms = 2000L;

static long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void nap(void) {
  struct timespec ts = {0, 50000L};
  (void)nanosleep(&ts, NULL);
}

static uint64_t tag(uint64_t r, unsigned int word) {
  return 0x0E00000000000000ull | (r << 8) | word;
}

/* Rank 1's view of the round, reset by the warm-up writer before E and F can
 * run, and read by the hook on the thread that reports a step and by the
 * round's EDTs. */
static _Atomic(arts_guid_t) g_x;
static _Atomic(struct arts_db_s *) g_db; /* rank 1's descriptor of X */
static _Atomic(int) g_on;
static _Atomic(arts_guid_t) g_e_guid;
static _Atomic(arts_guid_t) g_f_guid;
static _Atomic(int) g_e_claimed;
static _Atomic(uintptr_t) g_e_thread;
static _Atomic(struct arts_cut_s *) g_f_rec;
static _Atomic(uint32_t) g_f_due_at_open; /* F's record's due as E's hold
                                              opened */
static _Atomic(struct arts_edt_queue_s *) g_f_q;
static _Atomic(int) g_f_returned;
static _Atomic(int) g_f_closed_in_e; /* F's record closed when E's release
                                        returned, F's queue run to its end */
static _Atomic(unsigned int) g_claims;
static _Atomic(unsigned int) g_pushes;
static _Atomic(unsigned int) g_hold_ok;
static _Atomic(unsigned int) g_missed;
static _Atomic(unsigned int) g_bad;
static _Atomic(unsigned int) g_runs[2];
/* A count on F, taken in its body and dropped by the check: F's record and
 * queue stay readable after F's last operation ran. */
static _Atomic(arts_shared_ptr_t) g_f_cb;
static _Atomic(unsigned int) g_total_claims;
static _Atomic(unsigned int) g_total_pushes;

static unsigned int ld(_Atomic(unsigned int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}
static int ldi(_Atomic(int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}
static uintptr_t self_id(void) { return (uintptr_t)pthread_self(); }

static void bad(const char *what) {
  printf("FAIL: " HNAME ": %s\n", what);
  (void)atomic_fetch_add_explicit(&g_bad, 1u, memory_order_acq_rel);
  arts_test_fail();
}

static bool wait_for(bool (*ready)(void)) {
  long deadline = now_ms() + g_hold_ms;
  while (!ready()) {
    if (now_ms() > deadline) {
      return false;
    }
    nap();
  }
  return true;
}

/* F's entry is on the held round, F's call returned and F's EDT has ended:
 * its producer put its queue's baton down with END, so the thread that
 * closes F's record holds F's queue. */
static bool f_ended(void) {
  struct arts_edt_queue_s *q =
      atomic_load_explicit(&g_f_q, memory_order_acquire);
  return atomic_load_explicit(&g_f_rec, memory_order_acquire) != NULL &&
         ldi(&g_f_returned) != 0 && q != NULL &&
         atomic_load_explicit(&q->qw, memory_order_acquire) ==
             ARTS_EDT_QUEUE_END;
}

static void list_hook(arts_guid_t db, unsigned int step) {
  if (atomic_load_explicit(&g_on, memory_order_acquire) == 0 ||
      db != atomic_load_explicit(&g_x, memory_order_acquire)) {
    return;
  }
  struct arts_edt_s *cur = arts_current_edt;
  arts_guid_t g = cur != NULL ? cur->guid : NULL_GUID;
  switch (step) {
  case ARTS_DB_INV_LIST_STEP_ROUND_CLAIMED:
    (void)atomic_fetch_add_explicit(&g_claims, 1u, memory_order_acq_rel);
    (void)atomic_fetch_add_explicit(&g_total_claims, 1u, memory_order_relaxed);
    if (g != atomic_load_explicit(&g_e_guid, memory_order_acquire) ||
        ldi(&g_e_claimed) != 0) {
      if (g == atomic_load_explicit(&g_f_guid, memory_order_acquire)) {
        bad("F's release claimed the round E's release holds");
      }
      return;
    }
    atomic_store_explicit(&g_e_thread, self_id(), memory_order_release);
    atomic_store_explicit(&g_e_claimed, 1, memory_order_release);
    if (wait_for(f_ended)) {
      (void)atomic_fetch_add_explicit(&g_hold_ok, 1u, memory_order_acq_rel);
      struct arts_cut_s *c =
          atomic_load_explicit(&g_f_rec, memory_order_acquire);
      atomic_store_explicit(&g_f_due_at_open,
                            atomic_load_explicit(&c->due, memory_order_acquire),
                            memory_order_release);
    } else {
      (void)atomic_fetch_add_explicit(&g_missed, 1u, memory_order_acq_rel);
    }
    return;
  case ARTS_DB_INV_LIST_STEP_ROUND_PUSHED: {
    (void)atomic_fetch_add_explicit(&g_pushes, 1u, memory_order_acq_rel);
    (void)atomic_fetch_add_explicit(&g_total_pushes, 1u, memory_order_relaxed);
    if (g != atomic_load_explicit(&g_f_guid, memory_order_acquire) ||
        atomic_load_explicit(&g_f_rec, memory_order_acquire) != NULL) {
      return;
    }
    /* The entry F just pushed is the held round's newest: no other write
     * half of X runs while E holds the round and F is the turn's other
     * writer. */
    struct arts_db_s *d = atomic_load_explicit(&g_db, memory_order_acquire);
    uintptr_t rq = atomic_load_explicit(&d->cache.round.round_queue,
                                        memory_order_acquire);
    struct arts_db_inv_entry_s *e =
        (struct arts_db_inv_entry_s *)(rq & ~INV_ROUND_OPEN);
    if ((rq & INV_ROUND_OPEN) == 0u || e == NULL) {
      bad("F's push left no entry on a held round");
      return;
    }
    atomic_store_explicit(&g_f_rec, e->cut, memory_order_release);
    return;
  }
  default:
    return;
  }
}

static void round_create(uint64_t r, arts_guid_t prev_done);

/* rank 1, after the round's group.  paramv: the round. */
static void check1(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t r = paramv[0];
  atomic_store_explicit(&g_on, 0, memory_order_release);
  struct arts_db_s *d = atomic_load_explicit(&g_db, memory_order_acquire);
  if (atomic_load_explicit(&d->cache.round.round_queue,
                           memory_order_acquire) != 0u ||
      atomic_load_explicit(&d->cache.round.round_acks, memory_order_acquire) !=
          0u) {
    bad("rank 1's round was not idle after every writer's completion");
  }
  bool formed = ld(&g_missed) == 0u && ld(&g_hold_ok) == 1u &&
                ld(&g_bad) == 0u && ld(&g_claims) >= 1u &&
                ld(&g_pushes) == 1u &&
                atomic_load_explicit(&g_f_due_at_open, memory_order_acquire) ==
                    1u &&
                ldi(&g_f_closed_in_e) != 0 && ld(&g_runs[0]) == 1u &&
                ld(&g_runs[1]) == 1u;
  if (!formed) {
    printf("FAIL: " HNAME " round %llu: the schedule did not form (missed %u, "
           "hold %u, bad %u, claims %u, pushes %u, F's due at the open %u, F "
           "closed inside E's release %d, runs %u/%u)\n",
           (unsigned long long)r, ld(&g_missed), ld(&g_hold_ok), ld(&g_bad),
           ld(&g_claims), ld(&g_pushes),
           atomic_load_explicit(&g_f_due_at_open, memory_order_acquire),
           ldi(&g_f_closed_in_e), ld(&g_runs[0]), ld(&g_runs[1]));
    arts_test_fail();
  } else {
    printf(HNAME " round %llu formed\n", (unsigned long long)r);
  }
  arts_shared_ptr_t fh =
      atomic_exchange_explicit(&g_f_cb, NULL, memory_order_acq_rel);
  arts_shared_release(&fh);
  if (r + 1u == g_rounds) {
    printf(HNAME " rank 1 steps: ROUND_CLAIMED=%u ROUND_PUSHED=%u\n",
           ld(&g_total_claims), ld(&g_total_pushes));
  }
}

/* rank 0, after rank 1's check and the previous round's step.  paramv: the
 * round, this EDT's completion event. */
static void next_round(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t r = paramv[0];
  if (r + 1u < g_rounds) {
    round_create(r + 1u, (arts_guid_t)paramv[1]);
    return;
  }
  if (arts_test_status() == 0) {
    printf("PASS: " HNAME ": %llu rounds, every pushed entry's unit taken by "
           "the finishing worker\n",
           (unsigned long long)g_rounds);
  }
  arts_shutdown();
}

/* paramv: the round, the writer (0: E, 1: F).  depv[0]: X, read; depv[1]:
 * the writer's satisfy. */
static void successor(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[0];
  unsigned int k = (unsigned int)paramv[1];
  if (atomic_fetch_add_explicit(&g_runs[k], 1u, memory_order_acq_rel) != 0u) {
    bad("a successor ran twice");
  }
  const uint64_t *x = (const uint64_t *)depv[0].ptr;
  unsigned int lo = k == 0u ? 0u : E_WORDS;
  unsigned int hi = k == 0u ? E_WORDS : WORDS;
  for (unsigned int j = lo; j < hi; j++) {
    if (x == NULL || x[j] != tag(r, j)) {
      bad(k == 0u ? "E's successor read other words than E wrote"
                  : "F's successor read other words than F wrote");
      return;
    }
  }
}

static bool e_claimed(void) { return ldi(&g_e_claimed) != 0; }

/* paramv: the round, the writer, its successor.  depv[0]: X, written;
 * depv[1]: the warm-up writer's completion. */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[0];
  unsigned int k = (unsigned int)paramv[1];
  arts_guid_t succ = (arts_guid_t)paramv[2];
  arts_guid_t x = depv[0].guid;
  uint64_t *w = (uint64_t *)depv[0].ptr;
  unsigned int lo = k == 0u ? 0u : E_WORDS;
  unsigned int hi = k == 0u ? E_WORDS : WORDS;
  for (unsigned int j = lo; w != NULL && j < hi; j++) {
    w[j] = tag(r, j);
  }
  if (k == 1u) {
    atomic_store_explicit(&g_f_cb, arts_shared_copy(arts_current_edt->self_cb),
                          memory_order_release);
    if (!wait_for(e_claimed)) {
      (void)atomic_fetch_add_explicit(&g_missed, 1u, memory_order_acq_rel);
    }
  }
  struct arts_cut_s *open = NULL;
  if (k == 0u) {
    struct arts_edt_s *me = arts_current_edt;
    open = arts_edt_queue_open_cut(&me->q, me->self_cb, NULL, succ,
                                   ARTS_CUT_SYNC_MARK);
  }
  arts_db_release(x);
  if (k == 0u) {
    /* E's round ran inside this call: F's record must have closed here, its
     * parked operations and its end run on this worker. */
    struct arts_cut_s *c = atomic_load_explicit(&g_f_rec, memory_order_acquire);
    struct arts_edt_queue_s *q =
        atomic_load_explicit(&g_f_q, memory_order_acquire);
    bool closed =
        c != NULL && q != NULL &&
        atomic_load_explicit(&c->done, memory_order_acquire) == 1u &&
        (atomic_load_explicit(&q->qw, memory_order_acquire) &
         ARTS_EDT_QUEUE_FINAL) != 0u &&
        atomic_load_explicit(&g_e_thread, memory_order_acquire) == self_id();
    atomic_store_explicit(&g_f_closed_in_e, closed, memory_order_release);
  } else {
    atomic_store_explicit(&g_f_q, arts_current_edt->q, memory_order_release);
    atomic_store_explicit(&g_f_returned, 1, memory_order_release);
  }
  arts_edt_satisfy_slot(succ, 1, NULL_GUID, DB_MODE_SCALAR);
  if (open != NULL && arts_cut_frame_drop(open)) {
    arts_edt_queue_continue(open, NULL);
  }
}

/* The warm-up writer on rank 1: takes X's grant, so its release's round
 * retires rank 0's copy and empties rank 1's list.  paramv: the round, E,
 * F.  depv[0]: X, written. */
static void warmup(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t x = depv[0].guid;
  arts_shared_ptr_t h = arts_route_table_lookup_db(x);
  struct arts_db_s *d = (struct arts_db_s *)arts_shared_get(h);
  arts_shared_release(&h);
  if (d == NULL) {
    bad("rank 1's warm-up writer holds X with no descriptor");
    return;
  }
  atomic_store_explicit(&g_on, 0, memory_order_release);
  atomic_store_explicit(&g_db, d, memory_order_relaxed);
  atomic_store_explicit(&g_e_guid, (arts_guid_t)paramv[1],
                        memory_order_relaxed);
  atomic_store_explicit(&g_f_guid, (arts_guid_t)paramv[2],
                        memory_order_relaxed);
  atomic_store_explicit(&g_e_claimed, 0, memory_order_relaxed);
  atomic_store_explicit(&g_e_thread, (uintptr_t)0, memory_order_relaxed);
  atomic_store_explicit(&g_f_rec, NULL, memory_order_relaxed);
  atomic_store_explicit(&g_f_due_at_open, UINT32_MAX, memory_order_relaxed);
  atomic_store_explicit(&g_f_q, NULL, memory_order_relaxed);
  atomic_store_explicit(&g_f_returned, 0, memory_order_relaxed);
  atomic_store_explicit(&g_f_closed_in_e, 0, memory_order_relaxed);
  atomic_store_explicit(&g_claims, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_pushes, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_hold_ok, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_missed, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_bad, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_runs[0], 0u, memory_order_relaxed);
  atomic_store_explicit(&g_runs[1], 0u, memory_order_relaxed);
  atomic_store_explicit(&g_x, x, memory_order_release);
}

static bool round_idle(void) {
  struct arts_db_s *d = atomic_load_explicit(&g_db, memory_order_acquire);
  return atomic_load_explicit(&d->cache.round.round_queue,
                              memory_order_acquire) == 0u &&
         atomic_load_explicit(&d->cache.round.round_acks,
                              memory_order_acquire) == 0u;
}

/* Arms the hook once the warm-up writer completed and rank 1's round is
 * idle, so the warm-up's round is not one of the round's steps: its finish,
 * on the progress thread of its last ack, runs the warm-up's continuation
 * (and so its completion) before it ends the round's hold, and E's release
 * would push on that held round.  depv[0]: that completion. */
static void arm(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (!wait_for(round_idle)) {
    bad("rank 1's round stayed held after the warm-up writer's completion");
  }
  atomic_store_explicit(&g_on, 1, memory_order_release);
}

static arts_guid_t latch1(void) {
  return arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
}

/* Round r, from rank 0; its last step also follows the completion prev_done
 * names (the previous round's), so the end follows every EDT's completion. */
static void round_create(uint64_t r, arts_guid_t prev_done) {
  void *p = NULL;
  arts_guid_t x =
      arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  memset(p, 0, WORDS * sizeof(uint64_t));
  arts_db_release(x);

  arts_guid_t group = latch1();
  arts_guid_t wu_done = latch1();
  arts_guid_t armed = latch1();
  arts_guid_t c1_done = latch1();
  arts_guid_t nx_done = latch1();
  uint64_t rp = r;
  uint64_t np[2] = {r, (uint64_t)nx_done};
  arts_edt_hint_t on1 = {
      .rank = 1, .group = group, .worker = ARTS_HINT_ANY_WORKER};
  arts_guid_t nx =
      arts_edt_create(next_round, 2, np, prev_done != NULL_GUID ? 2u : 1u, NULL,
                      &(arts_edt_hint_t){.rank = 0,
                                         .completion_event = nx_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t c1 =
      arts_edt_create(check1, 1, &rp, 1u, NULL,
                      &(arts_edt_hint_t){.rank = 1,
                                         .completion_event = c1_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t succ[2];
  arts_guid_t wr[2];
  for (unsigned int k = 0; k < 2u; k++) {
    uint64_t sp[2] = {r, k};
    succ[k] = arts_edt_create(successor, 2, sp, 2u, NULL, &on1);
  }
  for (unsigned int k = 0; k < 2u; k++) {
    uint64_t wp[3] = {r, k, (uint64_t)succ[k]};
    wr[k] = arts_edt_create(writer, 3, wp, 2u, NULL, &on1);
  }
  uint64_t up[3] = {r, (uint64_t)wr[0], (uint64_t)wr[1]};
  arts_guid_t wu =
      arts_edt_create(warmup, 3, up, 1u, NULL,
                      &(arts_edt_hint_t){.rank = 1,
                                         .group = group,
                                         .completion_event = wu_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t am =
      arts_edt_create(arm, 0, NULL, 1u, NULL,
                      &(arts_edt_hint_t){.rank = 1,
                                         .group = group,
                                         .completion_event = armed,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, c1, 0, DB_MODE_SCALAR);
  arts_add_dependence(c1_done, nx, 0, DB_MODE_SCALAR);
  if (prev_done != NULL_GUID) {
    arts_add_dependence(prev_done, nx, 1, DB_MODE_SCALAR);
  }
  arts_add_dependence(x, wu, 0, DB_MODE_RW);
  arts_add_dependence(wu_done, am, 0, DB_MODE_SCALAR);
  for (unsigned int k = 0; k < 2u; k++) {
    arts_add_dependence(x, succ[k], 0, DB_MODE_RO);
    arts_add_dependence(x, wr[k], 0, DB_MODE_RW);
    arts_add_dependence(armed, wr[k], 1, DB_MODE_SCALAR);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != 0u) {
    printf("FAIL: " HNAME ": needs two ranks, main on rank 0\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  round_create(0u, NULL_GUID);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_rounds = strtoull(argv[1], NULL, 10);
  }
  if (argc > 2) {
    g_hold_ms = strtol(argv[2], NULL, 10);
  }
  if (g_rounds == 0u || g_hold_ms <= 0L) {
    printf("FAIL: " HNAME ": give <rounds> <hold ms>\n");
    return 1;
  }
  arts_db_inv_list_step_hook = list_hook;
  return arts_rt(argc, argv);
}
