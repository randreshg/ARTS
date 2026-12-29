/* SPDX-License-Identifier: Apache-2.0
 *
 * Two writers of one block meet on the block's home rank, where the
 * invalidation round runs inside the releasing call (whitebox).  A round that
 * finds no copy to retire finishes on the worker that ran it, and its
 * acknowledgement there closes the records it covers, other EDTs' included,
 * and runs the operations their EDTs parked behind them, nested in that
 * worker's call with the round still held: a parked publish of the block then
 * pushes its entry on the held round and returns, and the finish's loop takes
 * that entry on the same worker.
 *
 * X is homed on rank 0, and no other rank ever holds a copy of it, so no
 * round has a target.  Each round, E and F on rank 0 hold X for writing in
 * one turn and each writes words of its own (writers sharing a turn are not
 * ordered with each other, so no word has a last writer); each then
 * publishes X, satisfies its successor and publishes X again, and its end
 * releases X.  F's later operations park behind its first publish's record
 * until that record closes.  X's publish-flight steps
 * (arts_db_publish_step_hook) are held on rank 0 so that each round takes one
 * of three legal schedules of the two workers, in turn:
 *   joined: E waits at PUSHED until F has pushed, and F at PUSHED until E's
 *     acknowledgement began, so E claims the flight and stamps it over F's
 *     version and F joins it; E's acknowledgement, held at its entry until
 *     F's call returned and F's EDT has ended, covers F;
 *   uncovered: F publishes only once E's acknowledgement began, after E's
 *     stamp, and joins E's flight; E's acknowledgement, held as above, finds
 *     F uncovered and relaunches, and the relaunch's publish pushes on the
 *     round E's worker holds: the relaunched flight's acknowledgement comes
 *     only after the relaunch left, from the round's loop, and covers F;
 *   later: E's acknowledgement waits at LANDED until F, which publishes only
 *     once E's flight landed, has claimed a flight of its own, pushed its
 *     entry on the held round and returned, and F's EDT has ended; the
 *     round's loop takes F's entry, whose acknowledgement finds F's record
 *     owing that flight's units alone.
 * Once F's EDT has ended, the thread that closes F's record holds F's queue.
 * In each schedule F's record is closed on E's worker, inside E's call, which
 * then runs F's satisfy and F's second publish there: that publish finds the
 * round held, pushes its entry and returns, its record owing its
 * acknowledgement's units, and the acknowledgement comes from the round's
 * loop on the same worker.
 *
 * Each successor, on rank 0 after its writer's satisfy, reads its writer's
 * words as written.  A checker, after both writers' and both successors'
 * completions, finds every successor run once, both writers' words in X, the
 * round's hold released, every hold opened on its condition and every forced
 * step in its place.  A hold is bounded by the program's second argument; a
 * round whose schedule did not form fails the run, and a record no thread
 * closes leaves the run to its time limit.
 *
 * Arguments: rounds, hold bound in ms.
 */
#if !defined(ARTS_VALIDITY_INV) || !defined(ARTS_READ_SOURCE_HOME)
#error "the cells whose invalidation round runs inside the releasing call"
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

#define HNAME "inv_round_meets_on_home"
#define WORDS 8u
#define E_WORDS 4u /* E writes words [0, E_WORDS), F the rest */

enum { SHAPE_JOINED, SHAPE_UNCOVERED, SHAPE_LATER, SHAPE_COUNT };
static const char *const shape_name[SHAPE_COUNT] = {"joined", "uncovered",
                                                    "later"};

static uint64_t g_rounds = 21u;
static long g_hold_ms = 10000L;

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
  return 0x1A00000000000000ull | (r << 8) | word;
}

/* Rank 0's view of the round, reset by the round's setup before its writers
 * can run, and read by the hook on whichever thread reports a step and by
 * the round's EDTs. */
static arts_guid_t g_x;        /* written before any round */
static struct arts_db_s *g_db; /* X's home descriptor, kept installed */
static _Atomic(int) g_on;
static _Atomic(int) g_shape;
static _Atomic(arts_guid_t) g_e_guid;
static _Atomic(arts_guid_t) g_f_guid;
static _Atomic(struct arts_cut_s *) g_e_rec;
static _Atomic(struct arts_cut_s *) g_f_rec;
static _Atomic(struct arts_cut_s *) g_f2_rec;
static _Atomic(uint64_t) g_f_ver;
static _Atomic(uint64_t) g_f2_ver;
static _Atomic(int) g_e_ack;      /* E's flight's acknowledgement began */
static _Atomic(int) g_e_landed;   /* E's flight landed */
static _Atomic(int) g_f_returned; /* F's first publish returned */
static _Atomic(int) g_e_returned; /* E's first publish returned */
static _Atomic(struct arts_edt_queue_s *) g_f_q; /* F's queue */
static _Atomic(uintptr_t) g_holder;   /* the worker that holds the round */
static _Atomic(unsigned int) g_acks;  /* acknowledgements inside E's call */
static _Atomic(unsigned int) g_looks; /* LOOKED steps inside E's call */
static _Atomic(unsigned int) g_relaunches;
static _Atomic(int) g_f1_covered; /* joined: E's flight covered F */
static _Atomic(int) g_f1_checked; /* the next flight that covers F was seen */
static _Atomic(int) g_f1_entry;   /* later: F's flight came from the loop */
static _Atomic(int)
    g_relaunch_ok;                /* uncovered: its flight came from the loop */
static _Atomic(int) g_f2_held;    /* F's second publish found the round held */
static _Atomic(int) g_f2_checked; /* its flight's acknowledgement was seen */
static _Atomic(int) g_f2_entry;   /* and came back from the loop as an entry */
/* A count on each writer, taken at its body's start and dropped by the
 * checker: it keeps the writers' records readable after they close. */
static _Atomic(arts_shared_ptr_t) g_edt_cb[2];
static _Atomic(unsigned int) g_missed;
static _Atomic(unsigned int) g_bad;
static _Atomic(unsigned int) g_runs[2]; /* the successors' runs */

static unsigned int ld(_Atomic(unsigned int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}
static int ldi(_Atomic(int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}
static uint32_t due_of(_Atomic(struct arts_cut_s *) *slot) {
  struct arts_cut_s *c = atomic_load_explicit(slot, memory_order_acquire);
  return c != NULL ? atomic_load_explicit(&c->due, memory_order_acquire)
                   : UINT32_MAX;
}
static uint8_t done_of(_Atomic(struct arts_cut_s *) *slot) {
  struct arts_cut_s *c = atomic_load_explicit(slot, memory_order_acquire);
  return c != NULL ? atomic_load_explicit(&c->done, memory_order_acquire)
                   : 0xFFu;
}
static uintptr_t self_id(void) { return (uintptr_t)pthread_self(); }

static void bad(const char *what) {
  printf("FAIL: " HNAME " %s: %s\n",
         shape_name[atomic_load_explicit(&g_shape, memory_order_relaxed)],
         what);
  (void)atomic_fetch_add_explicit(&g_bad, 1u, memory_order_acq_rel);
  arts_test_fail();
}

static bool hold(bool (*ready)(void)) {
  long deadline = now_ms() + g_hold_ms;
  while (!ready()) {
    if (now_ms() > deadline) {
      (void)atomic_fetch_add_explicit(&g_missed, 1u, memory_order_acq_rel);
      return false;
    }
    nap();
  }
  return true;
}

static bool f_pushed(void) {
  return atomic_load_explicit(&g_f_rec, memory_order_acquire) != NULL;
}
static bool e_ack(void) { return ldi(&g_e_ack) != 0; }
static bool e_landed(void) { return ldi(&g_e_landed) != 0; }
/* F's first publish returned and F's EDT has ended: its producer put its
 * queue's baton down with END, so the thread that closes F's record holds
 * F's queue. */
static bool f_ended(void) {
  struct arts_edt_queue_s *q =
      atomic_load_explicit(&g_f_q, memory_order_acquire);
  return ldi(&g_f_returned) != 0 && q != NULL &&
         atomic_load_explicit(&q->qw, memory_order_acquire) ==
             ARTS_EDT_QUEUE_END;
}

/* The record whose waiter, at `version`, X's waiter stack holds: read where
 * no drain of the stack runs, which the round's holds make so. */
static struct arts_cut_s *waiter_record(uint64_t version) {
  for (arts_lf_link_t *n = atomic_load_explicit(&g_db->cache.pub_waiters.head,
                                                memory_order_acquire);
       n != NULL; n = atomic_load_explicit(&n->next, memory_order_acquire)) {
    struct arts_db_pub_waiter_s *w = (struct arts_db_pub_waiter_s *)n;
    if (w->version == version && w->cut != NULL && &w->cut->q.waiter == w) {
      return w->cut;
    }
  }
  return NULL;
}

static void step_hook(arts_guid_t db, unsigned int step, uint64_t version,
                      bool last) {
  (void)last;
  if (atomic_load_explicit(&g_on, memory_order_acquire) == 0 || db != g_x) {
    return;
  }
  int shape = atomic_load_explicit(&g_shape, memory_order_relaxed);
  bool inside = ldi(&g_e_returned) == 0; /* E's first publish not returned */
  switch (step) {
  case ARTS_DB_PUBLISH_STEP_PUSHED: {
    struct arts_edt_s *cur = arts_current_edt;
    arts_guid_t g = cur != NULL ? cur->guid : NULL_GUID;
    if (g == atomic_load_explicit(&g_e_guid, memory_order_acquire) &&
        atomic_load_explicit(&g_e_rec, memory_order_acquire) == NULL) {
      struct arts_cut_s *c = waiter_record(version);
      if (c == NULL) {
        bad("E's write half's waiter is not on the stack it pushed to");
        return;
      }
      atomic_store_explicit(&g_e_rec, c, memory_order_release);
      if (shape == SHAPE_JOINED) {
        (void)hold(f_pushed);
      }
      return;
    }
    if (g == atomic_load_explicit(&g_f_guid, memory_order_acquire) &&
        !f_pushed()) {
      struct arts_cut_s *c = waiter_record(version);
      if (c == NULL) {
        bad("F's write half's waiter is not on the stack it pushed to");
        return;
      }
      atomic_store_explicit(&g_f_ver, version, memory_order_relaxed);
      atomic_store_explicit(&g_f_rec, c, memory_order_release);
      if (shape == SHAPE_JOINED) {
        (void)hold(e_ack);
      }
      return;
    }
    if (inside && f_pushed() && done_of(&g_f_rec) == 1u &&
        atomic_load_explicit(&g_f2_rec, memory_order_acquire) == NULL) {
      /* F's second publish, run where F's record closed. */
      if (self_id() != atomic_load_explicit(&g_holder, memory_order_acquire)) {
        bad("F's parked publish ran on another thread than the worker that "
            "closed F's record");
      }
      uintptr_t rq =
          atomic_load_explicit(&g_db->round.round_queue, memory_order_acquire);
      atomic_store_explicit(&g_f2_held, (rq & INV_ROUND_OPEN) != 0u,
                            memory_order_relaxed);
      atomic_store_explicit(&g_f2_ver, version, memory_order_relaxed);
      atomic_store_explicit(&g_f2_rec, waiter_record(version),
                            memory_order_release);
    }
    return;
  }
  case ARTS_DB_PUBLISH_STEP_ACK: {
    if (!inside) {
      return;
    }
    unsigned int k =
        atomic_fetch_add_explicit(&g_acks, 1u, memory_order_acq_rel);
    if (k == 0u) {
      /* E's flight: no copy to retire, so the round finishes on E's worker
       * inside E's call, before E's frame dropped its own unit. */
      atomic_store_explicit(&g_holder, self_id(), memory_order_release);
      atomic_store_explicit(&g_e_ack, 1, memory_order_release);
      if (due_of(&g_e_rec) != 3u) {
        bad("E's acknowledgement came with E's frame's unit dropped: the "
            "round did not finish inside E's call");
      }
      if (shape == SHAPE_JOINED || shape == SHAPE_UNCOVERED) {
        (void)hold(f_ended);
      }
      return;
    }
    if (self_id() != atomic_load_explicit(&g_holder, memory_order_acquire)) {
      bad("an acknowledgement inside E's call ran on another thread than the "
          "round's holder");
    }
    struct arts_cut_s *f2 =
        atomic_load_explicit(&g_f2_rec, memory_order_acquire);
    if (f2 != NULL &&
        version >= atomic_load_explicit(&g_f2_ver, memory_order_relaxed)) {
      if (atomic_exchange_explicit(&g_f2_checked, 1, memory_order_acq_rel) !=
          0) {
        return; /* a later flight: F's end's release */
      }
      /* Its frame returned before the round ran its entry. */
      if (due_of(&g_f2_rec) == 2u && done_of(&g_f2_rec) == 0u) {
        atomic_store_explicit(&g_f2_entry, 1, memory_order_release);
      } else {
        bad("F's parked publish was acknowledged inside its own call: it "
            "claimed the round its worker held instead of pushing on it");
      }
      return;
    }
    if (version >= atomic_load_explicit(&g_f_ver, memory_order_relaxed) &&
        f_pushed() &&
        atomic_exchange_explicit(&g_f1_checked, 1, memory_order_acq_rel) == 0) {
      if (shape == SHAPE_UNCOVERED) {
        /* The relaunch's flight: it left before its acknowledgement. */
        atomic_store_explicit(&g_relaunch_ok,
                              ld(&g_relaunches) == 1u && due_of(&g_f_rec) == 1u,
                              memory_order_release);
      } else if (shape == SHAPE_LATER) {
        /* F's own flight, whose entry the loop took after F's call
         * returned. */
        atomic_store_explicit(&g_f1_entry,
                              due_of(&g_f_rec) == 2u && done_of(&g_f_rec) == 0u,
                              memory_order_release);
      }
    }
    return;
  }
  case ARTS_DB_PUBLISH_STEP_LOOKED:
    if (!inside) {
      return;
    }
    if (atomic_fetch_add_explicit(&g_looks, 1u, memory_order_acq_rel) == 0u) {
      /* E's flight sorted its drain; every unit it covers is still owed. */
      if (due_of(&g_e_rec) != 3u) {
        bad("E's record lost a unit before its acknowledgement's transition");
      }
      if (shape == SHAPE_JOINED) {
        atomic_store_explicit(
            &g_f1_covered,
            version >= atomic_load_explicit(&g_f_ver, memory_order_relaxed) &&
                due_of(&g_f_rec) == 1u,
            memory_order_release);
      }
    }
    return;
  case ARTS_DB_PUBLISH_STEP_RELAUNCHED:
    if (inside &&
        atomic_fetch_add_explicit(&g_relaunches, 1u, memory_order_acq_rel) ==
            0u &&
        due_of(&g_e_rec) != 3u) {
      bad("E's record lost a unit before its acknowledgement relaunched");
    }
    return;
  case ARTS_DB_PUBLISH_STEP_LANDED:
    if (!inside || ldi(&g_e_landed) != 0) {
      return;
    }
    /* The first landing inside E's call: E's flight's unless it relaunched. */
    if (ld(&g_relaunches) == 0u && due_of(&g_e_rec) != 3u) {
      bad("E's record lost a unit before its acknowledgement landed");
    }
    atomic_store_explicit(&g_e_landed, 1, memory_order_release);
    if (shape == SHAPE_LATER) {
      (void)hold(f_ended);
    }
    return;
  default:
    return;
  }
}

static void round_create(uint64_t r);

/* paramv: the round.  depv[0]: X, read; depv[1..4]: the completions of E, F
 * and their successors. */
static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[0];
  int shape = atomic_load_explicit(&g_shape, memory_order_relaxed);
  atomic_store_explicit(&g_on, 0, memory_order_release);
  const uint64_t *x = (const uint64_t *)depv[0].ptr;
  for (unsigned int j = 0; j < WORDS; j++) {
    if (x == NULL || x[j] != tag(r, j)) {
      bad("X does not hold each writer's words after both writers");
      break;
    }
  }
  uintptr_t rq =
      atomic_load_explicit(&g_db->round.round_queue, memory_order_acquire);
  uint32_t ra =
      atomic_load_explicit(&g_db->round.round_acks, memory_order_acquire);
  if (rq != 0u || ra != 0u) {
    bad("the round's hold was not released");
  }
  bool formed = ld(&g_missed) == 0u && ld(&g_bad) == 0u &&
                ld(&g_runs[0]) == 1u && ld(&g_runs[1]) == 1u &&
                ldi(&g_f2_held) != 0 && ldi(&g_f2_entry) != 0;
  switch (shape) {
  case SHAPE_JOINED:
    formed = formed && ldi(&g_f1_covered) != 0 && ld(&g_relaunches) == 0u;
    break;
  case SHAPE_UNCOVERED:
    formed = formed && ldi(&g_relaunch_ok) != 0 && ld(&g_relaunches) == 1u;
    break;
  default:
    formed = formed && ldi(&g_f1_entry) != 0 && ld(&g_relaunches) == 0u;
    break;
  }
  if (!formed) {
    printf("FAIL: " HNAME " round %llu (%s): the schedule did not form "
           "(missed %u, bad %u, runs %u/%u, acks %u, looks %u, relaunches %u, "
           "covered %d, relaunch %d, entry %d, parked publish held %d entry "
           "%d)\n",
           (unsigned long long)r, shape_name[shape], ld(&g_missed), ld(&g_bad),
           ld(&g_runs[0]), ld(&g_runs[1]), ld(&g_acks), ld(&g_looks),
           ld(&g_relaunches), ldi(&g_f1_covered), ldi(&g_relaunch_ok),
           ldi(&g_f1_entry), ldi(&g_f2_held), ldi(&g_f2_entry));
    arts_test_fail();
  } else {
    printf(HNAME " round %llu (%s) formed\n", (unsigned long long)r,
           shape_name[shape]);
  }
  for (unsigned int k = 0; k < 2u; k++) {
    arts_shared_ptr_t eh =
        atomic_exchange_explicit(&g_edt_cb[k], NULL, memory_order_acq_rel);
    arts_shared_release(&eh);
  }
  if (r + 1u < g_rounds) {
    round_create(r + 1u);
    return;
  }
  if (arts_test_status() == 0) {
    printf("PASS: " HNAME ": %llu rounds, every parked publish re-entered the "
           "held round\n",
           (unsigned long long)g_rounds);
  }
  arts_shutdown();
}

/* paramv: the round, the writer (0: E, 1: F).  depv[0]: X, read; depv[1]: the
 * writer's satisfy. */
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

static bool wait_for(bool (*ready)(void)) { return hold(ready); }

/* paramv: the round, the writer, its successor.  depv[0]: X, written. */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[0];
  unsigned int k = (unsigned int)paramv[1];
  arts_guid_t succ = (arts_guid_t)paramv[2];
  arts_guid_t x = depv[0].guid;
  uint64_t *w = (uint64_t *)depv[0].ptr;
  atomic_store_explicit(&g_edt_cb[k],
                        arts_shared_copy(arts_current_edt->self_cb),
                        memory_order_release);
  unsigned int lo = k == 0u ? 0u : E_WORDS;
  unsigned int hi = k == 0u ? E_WORDS : WORDS;
  for (unsigned int j = lo; w != NULL && j < hi; j++) {
    w[j] = tag(r, j);
  }
  int shape = atomic_load_explicit(&g_shape, memory_order_relaxed);
  if (k == 1u && shape == SHAPE_UNCOVERED) {
    (void)wait_for(e_ack);
  } else if (k == 1u && shape == SHAPE_LATER) {
    (void)wait_for(e_landed);
  }
  arts_db_publish(x);
  if (k == 0u) {
    atomic_store_explicit(&g_e_returned, 1, memory_order_release);
  } else {
    atomic_store_explicit(&g_f_q, arts_current_edt->q, memory_order_release);
    atomic_store_explicit(&g_f_returned, 1, memory_order_release);
  }
  arts_edt_satisfy_slot(succ, 1, NULL_GUID, DB_MODE_SCALAR);
  arts_db_publish(x);
}

static arts_guid_t done_event(void) {
  return arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
}

/* Round r on rank 0. */
static void round_create(uint64_t r) {
  atomic_store_explicit(&g_shape, (int)(r % SHAPE_COUNT), memory_order_relaxed);
  atomic_store_explicit(&g_e_rec, NULL, memory_order_relaxed);
  atomic_store_explicit(&g_f_rec, NULL, memory_order_relaxed);
  atomic_store_explicit(&g_f2_rec, NULL, memory_order_relaxed);
  atomic_store_explicit(&g_f_ver, UINT64_MAX, memory_order_relaxed);
  atomic_store_explicit(&g_f2_ver, UINT64_MAX, memory_order_relaxed);
  atomic_store_explicit(&g_e_ack, 0, memory_order_relaxed);
  atomic_store_explicit(&g_e_landed, 0, memory_order_relaxed);
  atomic_store_explicit(&g_f_returned, 0, memory_order_relaxed);
  atomic_store_explicit(&g_e_returned, 0, memory_order_relaxed);
  atomic_store_explicit(&g_f_q, NULL, memory_order_relaxed);
  atomic_store_explicit(&g_holder, (uintptr_t)0, memory_order_relaxed);
  atomic_store_explicit(&g_acks, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_looks, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_relaunches, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_f1_covered, 0, memory_order_relaxed);
  atomic_store_explicit(&g_f1_checked, 0, memory_order_relaxed);
  atomic_store_explicit(&g_f1_entry, 0, memory_order_relaxed);
  atomic_store_explicit(&g_relaunch_ok, 0, memory_order_relaxed);
  atomic_store_explicit(&g_f2_held, 0, memory_order_relaxed);
  atomic_store_explicit(&g_f2_checked, 0, memory_order_relaxed);
  atomic_store_explicit(&g_f2_entry, 0, memory_order_relaxed);
  atomic_store_explicit(&g_missed, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_bad, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_runs[0], 0u, memory_order_relaxed);
  atomic_store_explicit(&g_runs[1], 0u, memory_order_relaxed);

  arts_edt_hint_t on0 = {.rank = 0, .worker = ARTS_HINT_ANY_WORKER};
  arts_guid_t done[4];
  for (unsigned int i = 0; i < 4u; i++) {
    done[i] = done_event();
  }
  uint64_t cp = r;
  arts_guid_t chk = arts_edt_create(checker, 1, &cp, 5u, NULL, &on0);
  arts_guid_t succ[2];
  arts_guid_t wr[2];
  for (unsigned int k = 0; k < 2u; k++) {
    uint64_t sp[2] = {r, k};
    succ[k] =
        arts_edt_create(successor, 2, sp, 2u, NULL,
                        &(arts_edt_hint_t){.rank = 0,
                                           .completion_event = done[2u + k],
                                           .worker = ARTS_HINT_ANY_WORKER});
  }
  for (unsigned int k = 0; k < 2u; k++) {
    uint64_t wp[3] = {r, k, (uint64_t)succ[k]};
    wr[k] = arts_edt_create(writer, 3, wp, 1u, NULL,
                            &(arts_edt_hint_t){.rank = 0,
                                               .completion_event = done[k],
                                               .worker = ARTS_HINT_ANY_WORKER});
  }
  atomic_store_explicit(&g_e_guid, wr[0], memory_order_relaxed);
  atomic_store_explicit(&g_f_guid, wr[1], memory_order_relaxed);
  atomic_store_explicit(&g_on, 1, memory_order_release);
  arts_add_dependence(g_x, chk, 0, DB_MODE_RO);
  for (unsigned int i = 0; i < 4u; i++) {
    arts_add_dependence(done[i], chk, 1u + i, DB_MODE_SCALAR);
  }
  for (unsigned int k = 0; k < 2u; k++) {
    arts_add_dependence(g_x, succ[k], 0, DB_MODE_RO);
    arts_add_dependence(g_x, wr[k], 0, DB_MODE_RW);
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() < 2u || arts_get_current_rank() != 0u) {
    printf("FAIL: " HNAME ": needs two ranks, main on rank 0\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  void *p = NULL;
  arts_guid_t x =
      arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  memset(p, 0, WORDS * sizeof(uint64_t));
  arts_db_release(x);
  /* The home's descriptor stays installed for the whole run: X is never
   * destroyed. */
  arts_shared_ptr_t h = arts_route_table_lookup_db(x);
  g_db = (struct arts_db_s *)arts_shared_get(h);
  arts_shared_release(&h);
  g_x = x;
  if (g_db == NULL) {
    printf("FAIL: " HNAME ": X's home descriptor is not installed\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  round_create(0u);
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
  arts_db_publish_step_hook = step_hook;
  return arts_rt(argc, argv);
}
