/* SPDX-License-Identifier: Apache-2.0
 *
 * A release on the block's home rank under INV with the HOME read source,
 * taking the block's last write hold while another rank's write request
 * waits at the home: its count-dropping edge serves that request, on the
 * thread that takes the release's record's last unit (whitebox).  That
 * thread is the releasing worker, inside its release call, when the round
 * finds no copy to retire, and a progress thread of the home, inside the
 * round's hold, when the round is armed and that thread handles its last
 * INVALIDATE_ACK after the release's frame dropped its own unit.
 *
 * Each round makes a fresh block X, homed on rank 0.  In a round of the
 * progress kind a reader on rank 1 reads X first, so rank 1 holds a copy and
 * the home's round has a target; in a round of the worker kind no other rank
 * holds one.  A writer E on rank 0 writes words of its own, readies W1, a
 * writer on rank 1, and waits until W1's write request waits at the home
 * (where the home revokes the right, its own sentinel withdrawn for rank 1;
 * where the right comes back to the home, the request queued there and the
 * handler that queued it returned, so its claim of the home's serving baton,
 * the edge's only other claimant while E holds, is put down), then releases
 * X: its release takes X's last hold.  X's publish-flight steps
 * (arts_db_publish_step_hook) are watched on rank 0:
 *   worker: E's flight lands on E's worker inside E's call, E's record still
 *     owing its frame's unit; when E's release returns the edge has run and
 *     served W1's request (where the right comes back to the home, the home
 *     may already hold it again by then, handed back by W1's rank at its idle
 *     edge, so the served request's absence from the home's queue is what
 *     records its leaving);
 *   progress: E's flight lands on a progress thread with the round held and
 *     every acknowledgement of it in; that thread waits there until E's
 *     release returned, which finds the right still held, so the record owes
 *     its acknowledgement's units alone and that thread, inside the round's
 *     hold, takes both and runs the edge.
 * W1 is then granted the right with E's bytes, which it must read, writes
 * words of its own and releases.  A reader on rank 0 after W1 and E finds
 * both writers' words, a checker after it finds every forced step in its
 * place and destroys X.  A hold is bounded by the program's second argument;
 * a round that does not form fails the run, and a request that is never
 * served leaves it to its time limit.
 *
 * Arguments: rounds, hold bound in ms.
 */
#if !defined(ARTS_VALIDITY_INV) || !defined(ARTS_READ_SOURCE_HOME)
#error "the cells whose invalidation round runs inside the releasing call"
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
#include "arts/coherence/cut.h"
#include "arts/coherence/directory.h"
#include "arts/coherence/types.h"
#include "arts/edt.h"
#include "arts/edt_context.h"
#include "arts/gas/route_table.h"
#include "arts/utils/shared.h"

#define HNAME "inv_home_edge_on_closer"
#define WORDS 8u
#define E_WORDS 4u /* E writes words [0, E_WORDS), W1 the rest */

enum { KIND_WORKER, KIND_PROGRESS, KIND_COUNT };
static const char *const kind_name[KIND_COUNT] = {"worker", "progress"};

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
  return 0x2B00000000000000ull | (r << 8) | word;
}

/* The words of the home's write count: E's hold alone with a request
 * waiting, and nothing held once the edge served it. */
#ifdef ARTS_RETENTION_PURGE
#define WC_WAITING ARTS_GRANT_SEED_HOLDING
#else
#define WC_WAITING 1u /* the sentinel withdrawn for the requester */
#endif
#define WC_SERVED 0u

/* Rank 0's view of the round, reset by the round's setup before its writer
 * can run, and read by the hook on whichever thread reports a step. */
static _Atomic(arts_guid_t) g_x;
static _Atomic(struct arts_db_s *) g_db; /* X's home descriptor */
static _Atomic(int) g_on;
static _Atomic(int) g_kind;
static _Atomic(arts_guid_t) g_e_guid;
static _Atomic(struct arts_cut_s *) g_e_rec;
static _Atomic(int) g_waiting;   /* E saw the request wait at the home */
static _Atomic(int) g_released;  /* E's release returned */
static _Atomic(int) g_after_ok;  /* what E's release left */
static _Atomic(int) g_landed;    /* E's flight landed */
static _Atomic(int) g_closer_ok; /* on the thread and in the state forced */
static _Atomic(unsigned int) g_missed;
static _Atomic(unsigned int) g_bad;
static _Atomic(unsigned int) g_w1_runs;
static _Atomic(int) g_w1_read_ok;
static _Atomic(int) g_final_ok;
/* A count on E, taken at its body's start and dropped by the checker: it
 * keeps E's record readable after it closes. */
static _Atomic(arts_shared_ptr_t) g_e_cb;

static unsigned int ld(_Atomic(unsigned int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}
static int ldi(_Atomic(int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}
static struct arts_db_s *db(void) {
  return atomic_load_explicit(&g_db, memory_order_acquire);
}
static unsigned int wc(void) {
  return atomic_load_explicit(&db()->cache.writer_count, memory_order_acquire);
}
static uint32_t e_due(void) {
  struct arts_cut_s *c = atomic_load_explicit(&g_e_rec, memory_order_acquire);
  return c != NULL ? atomic_load_explicit(&c->due, memory_order_acquire)
                   : UINT32_MAX;
}
static uint8_t e_done(void) {
  struct arts_cut_s *c = atomic_load_explicit(&g_e_rec, memory_order_acquire);
  return c != NULL ? atomic_load_explicit(&c->done, memory_order_acquire)
                   : 0xFFu;
}

static void bad(const char *what) {
  printf("FAIL: " HNAME " %s: %s\n",
         kind_name[atomic_load_explicit(&g_kind, memory_order_relaxed)], what);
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

/* W1's request waits at the home: the home's word holds E's hold alone,
 * and, where the right comes back to the home, the request is queued and the
 * handler that queued it returned.  That handler claims the serving baton and
 * puts it down inside its call, and the dispatcher holds a reference on the
 * home descriptor across the call, so the descriptor's counted references
 * back at one, E's own acquisition pin, mean no dispatch of the request holds
 * one and the claim is put down. */
static bool request_waits(void) {
  struct arts_db_s *d = db();
  if (wc() != WC_WAITING) {
    return false;
  }
#ifdef ARTS_RETENTION_PURGE
  if (!arts_home_grantreq_queue_pending(&d->pending_rw) ||
      arts_shared_debug_refs(d->self_cb) != 1) {
    return false;
  }
  /* The count's relaxed read, made an acquire of the dispatcher's release of
   * its reference: the handler's put-down of the baton is then ordered before
   * the releasing writer's claim of it. */
  atomic_thread_fence(memory_order_acquire);
  return true;
#else
  (void)d;
  return true;
#endif
}

/* W1's request has left the home's queue: served, the right taken from the
 * home before the pop. */
static bool request_served(void) {
#ifdef ARTS_RETENTION_PURGE
  return !arts_home_grantreq_queue_pending(&db()->pending_rw);
#else
  return wc() == WC_SERVED;
#endif
}
static bool released(void) { return ldi(&g_released) != 0; }

/* The record whose waiter, at `version`, X's waiter stack holds. */
static struct arts_cut_s *waiter_record(uint64_t version) {
  for (arts_lf_link_t *n = atomic_load_explicit(&db()->cache.pub_waiters.head,
                                                memory_order_acquire);
       n != NULL; n = atomic_load_explicit(&n->next, memory_order_acquire)) {
    struct arts_db_pub_waiter_s *w = (struct arts_db_pub_waiter_s *)n;
    if (w->version == version && w->cut != NULL && &w->cut->q.waiter == w) {
      return w->cut;
    }
  }
  return NULL;
}

static void step_hook(arts_guid_t g, unsigned int step, uint64_t version,
                      bool last) {
  (void)last;
  if (atomic_load_explicit(&g_on, memory_order_acquire) == 0 ||
      g != atomic_load_explicit(&g_x, memory_order_acquire)) {
    return;
  }
  int kind = atomic_load_explicit(&g_kind, memory_order_relaxed);
  struct arts_edt_s *cur = arts_current_edt;
  arts_guid_t e = atomic_load_explicit(&g_e_guid, memory_order_acquire);
  switch (step) {
  case ARTS_DB_PUBLISH_STEP_PUSHED:
    if (cur != NULL && cur->guid == e &&
        atomic_load_explicit(&g_e_rec, memory_order_acquire) == NULL) {
      struct arts_cut_s *c = waiter_record(version);
      if (c == NULL) {
        bad("E's write half's waiter is not on the stack it pushed to");
      }
      atomic_store_explicit(&g_e_rec, c, memory_order_release);
    }
    return;
  case ARTS_DB_PUBLISH_STEP_LANDED: {
    if (atomic_exchange_explicit(&g_landed, 1, memory_order_acq_rel) != 0) {
      return;
    }
    struct arts_db_s *d = db();
    uintptr_t rq =
        atomic_load_explicit(&d->round.round_queue, memory_order_acquire);
    if ((rq & INV_ROUND_OPEN) == 0u) {
      bad("E's flight landed outside its round's hold");
      return;
    }
    if (kind == KIND_WORKER) {
      if (cur == NULL || cur->guid != e || e_due() != 3u) {
        bad("E's round, with no copy to retire, did not finish on E's "
            "worker inside E's release call");
        return;
      }
      atomic_store_explicit(&g_closer_ok, 1, memory_order_release);
      return;
    }
    if (cur != NULL ||
        atomic_load_explicit(&d->round.round_acks, memory_order_acquire) !=
            0u) {
      bad("E's armed round was not finished by the progress thread of its "
          "last acknowledgement");
      return;
    }
    if (!hold(released)) {
      return;
    }
    if (e_due() != 2u || e_done() != 0u) {
      bad("E's record does not owe its acknowledgement's units alone once "
          "E's release returned");
      return;
    }
    if (wc() != WC_WAITING) {
      bad("the right left before E's record's last unit was taken");
      return;
    }
    atomic_store_explicit(&g_closer_ok, 1, memory_order_release);
    return;
  }
  default:
    return;
  }
}

static void start_round(uint64_t r, uint64_t rounds);

enum { P_ROUND, P_ROUNDS, P_DB, P_W1_DONE, P_COUNT };

/* depv[0]: the final reader's completion. */
static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t r = paramv[P_ROUND];
  uint64_t rounds = paramv[P_ROUNDS];
  int kind = atomic_load_explicit(&g_kind, memory_order_relaxed);
  atomic_store_explicit(&g_on, 0, memory_order_release);
  arts_shared_ptr_t eh =
      atomic_exchange_explicit(&g_e_cb, NULL, memory_order_acq_rel);
  arts_shared_release(&eh);
  bool formed = ld(&g_missed) == 0u && ld(&g_bad) == 0u &&
                ldi(&g_waiting) != 0 && ldi(&g_after_ok) != 0 &&
                ldi(&g_closer_ok) != 0 && ld(&g_w1_runs) == 1u &&
                ldi(&g_w1_read_ok) != 0 && ldi(&g_final_ok) != 0;
  if (!formed) {
    printf("FAIL: " HNAME " round %llu (%s): the schedule did not form "
           "(missed %u, bad %u, waiting %d, after %d, closer %d, w1 runs %u "
           "read %d, final %d)\n",
           (unsigned long long)r, kind_name[kind], ld(&g_missed), ld(&g_bad),
           ldi(&g_waiting), ldi(&g_after_ok), ldi(&g_closer_ok), ld(&g_w1_runs),
           ldi(&g_w1_read_ok), ldi(&g_final_ok));
    arts_test_fail();
  } else {
    printf(HNAME " round %llu (%s) formed\n", (unsigned long long)r,
           kind_name[kind]);
  }
  arts_db_destroy((arts_guid_t)paramv[P_DB]);
  if (r + 1u < rounds) {
    start_round(r + 1u, rounds);
    return;
  }
  if (arts_test_status() == 0) {
    printf("PASS: " HNAME ": %llu rounds, each release's edge served the "
           "waiting request from its round's closer\n",
           (unsigned long long)rounds);
  }
  arts_shutdown();
}

/* On rank 0 after W1 and E.  depv[0]: X, read. */
static void final_reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[P_ROUND];
  const uint64_t *x = (const uint64_t *)depv[0].ptr;
  bool ok = x != NULL;
  for (unsigned int j = 0; ok && j < WORDS; j++) {
    ok = x[j] == tag(r, j);
  }
  if (!ok) {
    bad("X does not hold E's and W1's words after both");
  }
  atomic_store_explicit(&g_final_ok, ok ? 1 : 0, memory_order_release);
}

/* On rank 1.  depv[0]: X, written. */
static void w1_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[P_ROUND];
  uint64_t *x = (uint64_t *)depv[0].ptr;
  bool ok = x != NULL;
  for (unsigned int j = 0; ok && j < E_WORDS; j++) {
    ok = x[j] == tag(r, j);
  }
  for (unsigned int j = E_WORDS; x != NULL && j < WORDS; j++) {
    x[j] = tag(r, j);
  }
  /* Rank 1's verdict reaches rank 0's checker through W1's completion. */
  uint64_t verdict = ok ? 1u : 0u;
  arts_edt_satisfy_slot((arts_guid_t)paramv[P_COUNT], 1,
                        (arts_guid_t)(0x7000000ull + verdict), DB_MODE_SCALAR);
}

/* On rank 0, after W1's verdict and its completion and E's.  depv[1]: W1's
 * verdict, carried as a value. */
static void w1_verdict(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)atomic_fetch_add_explicit(&g_w1_runs, 1u, memory_order_acq_rel);
  bool ok = depv[1].guid == (arts_guid_t)(0x7000000ull + 1u);
  if (!ok) {
    bad("W1 read other bytes than E's after the right reached it");
  }
  atomic_store_explicit(&g_w1_read_ok, ok ? 1 : 0, memory_order_release);
}

/* On rank 0.  depv[0]: X, written; depv[1]: the reader's completion, in a
 * round of the progress kind. */
static void e_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[P_ROUND];
  int kind = atomic_load_explicit(&g_kind, memory_order_relaxed);
  arts_guid_t x = depv[0].guid;
  atomic_store_explicit(&g_e_cb, arts_shared_copy(arts_current_edt->self_cb),
                        memory_order_release);
  uint64_t *w = (uint64_t *)depv[0].ptr;
  for (unsigned int j = 0; w != NULL && j < E_WORDS; j++) {
    w[j] = tag(r, j);
  }
  arts_guid_t verdict = (arts_guid_t)paramv[P_COUNT];
  uint64_t wp[P_COUNT + 1] = {paramv[P_ROUND], paramv[P_ROUNDS], paramv[P_DB],
                              paramv[P_W1_DONE], (uint64_t)verdict};
  arts_guid_t w1 = arts_edt_create(
      w1_body, P_COUNT + 1, wp, 1u, NULL,
      &(arts_edt_hint_t){.rank = 1,
                         .completion_event = (arts_guid_t)paramv[P_W1_DONE],
                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(x, w1, 0, DB_MODE_RW);
  atomic_store_explicit(&g_waiting, hold(request_waits) ? 1 : 0,
                        memory_order_release);
  arts_db_release(x);
  /* Where the round had no copy to retire, its edge ran inside this call;
   * where it is armed, the closer waits for this point. */
  bool after = kind == KIND_WORKER ? request_served() : wc() == WC_WAITING;
  atomic_store_explicit(&g_after_ok, after ? 1 : 0, memory_order_release);
  if (ldi(&g_after_ok) == 0) {
    bad(kind == KIND_WORKER
            ? "W1's request had not been served when E's release call "
              "returned"
            : "the right left before the armed round's closer took E's "
              "record's last unit");
  }
  atomic_store_explicit(&g_released, 1, memory_order_release);
}

/* On rank 1.  depv[0]: X, read. */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

static arts_guid_t done_event(void) {
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  eh.rank = 0u;
  eh.auto_destroy = true;
  return arts_event_create(&eh);
}

/* On rank 0, X's home. */
static void start_round(uint64_t r, uint64_t rounds) {
  int kind = (int)(r % KIND_COUNT);
  void *ptr = NULL;
  arts_guid_t x =
      arts_db_create(&ptr, WORDS * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  memset(ptr, 0, WORDS * sizeof(uint64_t));
  arts_db_release(x);
  /* Installed until the checker's destroy, after every use of the round. */
  arts_shared_ptr_t h = arts_route_table_lookup_db(x);
  struct arts_db_s *d = (struct arts_db_s *)arts_shared_get(h);
  arts_shared_release(&h);
  if (d == NULL) {
    printf("FAIL: " HNAME ": X's home descriptor is not installed\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  atomic_store_explicit(&g_db, d, memory_order_relaxed);
  atomic_store_explicit(&g_x, x, memory_order_relaxed);
  atomic_store_explicit(&g_kind, kind, memory_order_relaxed);
  atomic_store_explicit(&g_e_rec, NULL, memory_order_relaxed);
  atomic_store_explicit(&g_waiting, 0, memory_order_relaxed);
  atomic_store_explicit(&g_released, 0, memory_order_relaxed);
  atomic_store_explicit(&g_after_ok, 0, memory_order_relaxed);
  atomic_store_explicit(&g_landed, 0, memory_order_relaxed);
  atomic_store_explicit(&g_closer_ok, 0, memory_order_relaxed);
  atomic_store_explicit(&g_missed, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_bad, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_w1_runs, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_w1_read_ok, 0, memory_order_relaxed);
  atomic_store_explicit(&g_final_ok, 0, memory_order_relaxed);

  arts_guid_t e_done_ev = done_event();
  arts_guid_t w1_done = done_event();
  arts_guid_t v_done = done_event();
  arts_guid_t fin_done = done_event();
  uint64_t p[P_COUNT] = {r, rounds, (uint64_t)x, (uint64_t)w1_done};
  arts_guid_t chk = arts_edt_create(
      checker, P_COUNT, p, 1u, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(fin_done, chk, 0, DB_MODE_SCALAR);
  arts_guid_t fin =
      arts_edt_create(final_reader, P_COUNT, p, 3u, NULL,
                      &(arts_edt_hint_t){.rank = 0,
                                         .completion_event = fin_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t vrd =
      arts_edt_create(w1_verdict, P_COUNT, p, 3u, NULL,
                      &(arts_edt_hint_t){.rank = 0,
                                         .completion_event = v_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(w1_done, vrd, 0, DB_MODE_SCALAR);
  arts_add_dependence(e_done_ev, vrd, 2, DB_MODE_SCALAR);
  uint64_t ep[P_COUNT + 1] = {r, rounds, (uint64_t)x, (uint64_t)w1_done,
                              (uint64_t)vrd};
  arts_guid_t e = arts_edt_create(
      e_body, P_COUNT + 1, ep, kind == KIND_PROGRESS ? 2u : 1u, NULL,
      &(arts_edt_hint_t){.rank = 0,
                         .completion_event = e_done_ev,
                         .worker = ARTS_HINT_ANY_WORKER});
  atomic_store_explicit(&g_e_guid, e, memory_order_relaxed);
  atomic_store_explicit(&g_on, 1, memory_order_release);
  arts_add_dependence(x, fin, 0, DB_MODE_RO);
  arts_add_dependence(v_done, fin, 1, DB_MODE_SCALAR);
  arts_add_dependence(e_done_ev, fin, 2, DB_MODE_SCALAR);
  if (kind == KIND_PROGRESS) {
    arts_guid_t rd_done = done_event();
    arts_guid_t rd =
        arts_edt_create(reader, 0, NULL, 1u, NULL,
                        &(arts_edt_hint_t){.rank = 1,
                                           .completion_event = rd_done,
                                           .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(rd_done, e, 1, DB_MODE_SCALAR);
    arts_add_dependence(x, rd, 0, DB_MODE_RO);
  }
  arts_add_dependence(x, e, 0, DB_MODE_RW);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  int argc = paramc > 0u ? (int)paramv[0] : 0;
  char **argv = paramc > 1u ? (char **)paramv[1] : NULL;
  uint64_t rounds = argc > 1 ? strtoull(argv[1], NULL, 10) : 0u;
  if (rounds == 0u || arts_get_total_ranks() < 2u ||
      arts_get_current_rank() != 0u) {
    printf("FAIL: " HNAME ": needs two ranks; arguments: <rounds> <hold "
           "ms>\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  start_round(0u, rounds);
}

int main(int argc, char **argv) {
  if (argc > 2) {
    g_hold_ms = strtol(argv[2], NULL, 10);
  }
  if (g_hold_ms <= 0L) {
    printf("FAIL: " HNAME ": give <rounds> <hold ms>\n");
    return 1;
  }
  arts_db_publish_step_hook = step_hook;
  return arts_rt(argc, argv);
}
