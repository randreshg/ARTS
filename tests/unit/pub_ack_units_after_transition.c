/* SPDX-License-Identifier: Apache-2.0
 *
 * A publish flight's acknowledgement takes the units of the records it
 * covered only after its own transition: once its landing CAS succeeded, or
 * once its relaunch left (whitebox).  Where a write half's record lies in its
 * EDT's queue, the unit that takes a record's count to zero runs the
 * release's continuation and the EDT's operations parked behind it, which may
 * run a parked write half of the same block; the flight word must already be
 * past the acknowledgement then.
 *
 * Every round runs on rank 1 against X, homed on rank 0, whose write grant
 * rank 1 holds for the round: kept from the first round on where the
 * retention keeps it; where it hands the right back (PURGE), asked for again
 * each round, the landed round's release, the rank's last hold, winning the
 * hand-back's claim and carrying it on its own flight, whose acknowledgement
 * is the home's reply to the accept, and the relaunched round's last edge
 * returning it on its own, F's record ending only at that return's answer.
 * No other push wins the claim.  The block's publish-flight steps
 * (arts_db_publish_step_hook) are watched on rank 1:
 *
 *   landed: E writes X and releases it.  Its frame registers its waiter
 *     (PUSHED, where the hook takes E's record from the waiter it pushed and a
 *     count on E that keeps the record readable), claims the flight and drops
 *     its own unit.  The acknowledgement waits at its entry until E's frame
 *     has dropped, so only the acknowledgement's units are owed; at its
 *     LOOKED and LANDED steps E's record must still owe both.
 *   relaunched: E satisfies F, then, once F's body began (so F holds X for
 *     writing too, in E's turn), writes and releases X as above; F, which
 *     writes nothing, releases X once E's release returned, so its waiter is
 *     at a later version and it joins E's flight.
 *     E's acknowledgement waits at its entry until F's frame has dropped; it
 *     covers E's record and not F's, so it relaunches: at its LOOKED and
 *     RELAUNCHED steps E's record must still owe both units, and at the
 *     relaunched flight's LOOKED and LANDED steps F's record must still owe
 *     its one.
 *
 * Each round's checker runs after the EDTs' satisfies, which wait behind
 * their records: every record is then done with nothing owed, every step of
 * the round came, and no hold ran out.  A hold is bounded by its argument; a
 * round whose schedule did not form fails the run.  The test pins the row,
 * not its consequence: a unit taken inside the handler's loop shows as a
 * record done at a step where it must still be open.
 *
 * Arguments: rounds, hold bound in ms.
 */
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
#include "arts/gas/route_table.h"
#include "arts/utils/shared.h"

#define HNAME "pub_ack_units_after_transition"
#define WORDS 8u

static uint64_t g_rounds = 20u;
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

/* Rank 1's view of the round it is in, written before the round's first
 * release and read by the hook on whichever thread reports a step, and by
 * the round's checker. */
static _Atomic(arts_guid_t) g_x;
static _Atomic(struct arts_db_cache_s *) g_cache;
static _Atomic(int) g_on;
static _Atomic(int) g_relaunch; /* the round's shape */
static _Atomic(unsigned int) g_pushed;
static _Atomic(struct arts_cut_s *) g_rec[2];
static _Atomic(uint64_t) g_ver[2];
static _Atomic(arts_shared_ptr_t) g_edt_cb[2];
static _Atomic(int) g_e_released;
static _Atomic(unsigned int) g_acks;
static _Atomic(unsigned int) g_looks;
static _Atomic(unsigned int) g_landed;
static _Atomic(unsigned int) g_relaunched;
static _Atomic(unsigned int) g_missed;
static _Atomic(unsigned int) g_bad;

static unsigned int ld(_Atomic(unsigned int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}
static struct arts_cut_s *rec(unsigned int k) {
  return atomic_load_explicit(&g_rec[k], memory_order_acquire);
}
static uint32_t due_of(unsigned int k) {
  struct arts_cut_s *c = rec(k);
  return c != NULL ? atomic_load_explicit(&c->due, memory_order_acquire)
                   : UINT32_MAX;
}
static uint8_t done_of(unsigned int k) {
  struct arts_cut_s *c = rec(k);
  return c != NULL ? atomic_load_explicit(&c->done, memory_order_acquire)
                   : 0xFFu;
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

/* E's frame dropped its own unit: its waiter's and its gate's are owed. */
static bool e_dropped(void) { return due_of(0) == 2u; }
/* And F's frame, which joined, dropped its: its waiter's is owed. */
static bool both_dropped(void) {
  return e_dropped() && ld(&g_pushed) == 2u && due_of(1) == 1u;
}

/* At a step of the handler's that precedes its units, record k still owes
 * `want` and is open. */
static void still_open(unsigned int k, uint32_t want, const char *at) {
  uint32_t d = due_of(k);
  uint8_t dn = done_of(k);
  if (d != want || dn != 0u) {
    printf("FAIL: " HNAME ": at %s the %s record owes %u unit(s) and is %s; "
           "expected %u owed and open\n",
           at, k == 0u ? "claimer's" : "joiner's", (unsigned int)d,
           dn == 1u ? "done" : "open", (unsigned int)want);
    (void)atomic_fetch_add_explicit(&g_bad, 1u, memory_order_acq_rel);
    arts_test_fail();
  }
}

static void step_hook(arts_guid_t db, unsigned int step, uint64_t version,
                      bool last) {
  if (atomic_load_explicit(&g_on, memory_order_acquire) == 0 ||
      db != atomic_load_explicit(&g_x, memory_order_acquire)) {
    return;
  }
  bool relaunch = atomic_load_explicit(&g_relaunch, memory_order_acquire) != 0;
#ifdef ARTS_RETENTION_PURGE
  bool won = step == ARTS_DB_PUBLISH_STEP_PUSHED && !relaunch;
#else
  bool won = false;
#endif
  if (last != won) {
    printf("FAIL: " HNAME ": a release here %s a hand-back claim\n",
           last ? "won" : "did not win");
    arts_test_fail();
  }
  switch (step) {
  case ARTS_DB_PUBLISH_STEP_PUSHED: {
    /* On the releasing EDT's own thread, at its call: the waiter it just
     * pushed tops the block's stack, nothing else of the round pushing or
     * draining meanwhile.  The EDT took a count on itself before its
     * release, which keeps the record readable after it closes. */
    unsigned int k = ld(&g_pushed);
    struct arts_db_cache_s *cache =
        atomic_load_explicit(&g_cache, memory_order_acquire);
    struct arts_db_pub_waiter_s *w =
        cache != NULL ? (struct arts_db_pub_waiter_s *)atomic_load_explicit(
                            &cache->pub_waiters.head, memory_order_acquire)
                      : NULL;
    if (k >= 2u || w == NULL || w->version != version || w->cut == NULL ||
        &w->cut->q.waiter != w ||
        atomic_load_explicit(&g_edt_cb[k], memory_order_acquire) == NULL) {
      printf("FAIL: " HNAME ": a write half's record is not the waiter it "
             "pushed\n");
      arts_test_fail();
      return;
    }
    atomic_store_explicit(&g_ver[k], version, memory_order_relaxed);
    atomic_store_explicit(&g_rec[k], w->cut, memory_order_release);
    (void)atomic_fetch_add_explicit(&g_pushed, 1u, memory_order_acq_rel);
    return;
  }
  case ARTS_DB_PUBLISH_STEP_ACK:
    if (atomic_fetch_add_explicit(&g_acks, 1u, memory_order_acq_rel) == 0u) {
      (void)hold(relaunch ? both_dropped : e_dropped);
    }
    return;
  case ARTS_DB_PUBLISH_STEP_LOOKED:
    (void)atomic_fetch_add_explicit(&g_looks, 1u, memory_order_acq_rel);
    if (version == atomic_load_explicit(&g_ver[0], memory_order_acquire)) {
      still_open(0u, 2u, "the first acknowledgement's LOOKED");
    } else {
      still_open(1u, 1u, "the relaunch's acknowledgement's LOOKED");
    }
    return;
  case ARTS_DB_PUBLISH_STEP_RELAUNCHED:
    (void)atomic_fetch_add_explicit(&g_relaunched, 1u, memory_order_acq_rel);
    still_open(0u, 2u, "RELAUNCHED");
    return;
  case ARTS_DB_PUBLISH_STEP_LANDED:
    (void)atomic_fetch_add_explicit(&g_landed, 1u, memory_order_acq_rel);
    if (relaunch) {
      still_open(1u, 1u, "the relaunch's LANDED");
    } else {
      still_open(0u, 2u, "LANDED");
    }
    return;
  default:
    return;
  }
}

static void round_create(uint64_t r);

/* paramv[0]: the round.  Its EDTs' satisfies, which wait behind their
 * records, have run: every record is done and owes nothing, every step of
 * the round came, and the counts the hook took on the EDTs go. */
static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t r = paramv[0];
  bool relaunch = atomic_load_explicit(&g_relaunch, memory_order_acquire) != 0;
  atomic_store_explicit(&g_on, 0, memory_order_release);
  unsigned int n = relaunch ? 2u : 1u;
  bool formed = ld(&g_pushed) == n && ld(&g_missed) == 0u && ld(&g_bad) == 0u &&
                ld(&g_acks) == n && ld(&g_looks) == n && ld(&g_landed) == 1u &&
                ld(&g_relaunched) == (relaunch ? 1u : 0u);
  for (unsigned int k = 0; k < n; k++) {
    formed = formed && done_of(k) == 1u && due_of(k) == 0u;
  }
  if (!formed) {
    printf("FAIL: " HNAME " round %llu (%s): the schedule did not form "
           "(pushed %u, missed %u, bad %u, acks %u, looks %u, landed %u, "
           "relaunched %u, done %u/%u, due %u/%u)\n",
           (unsigned long long)r, relaunch ? "relaunched" : "landed",
           ld(&g_pushed), ld(&g_missed), ld(&g_bad), ld(&g_acks), ld(&g_looks),
           ld(&g_landed), ld(&g_relaunched), (unsigned int)done_of(0),
           (unsigned int)done_of(1), (unsigned int)due_of(0),
           (unsigned int)due_of(1));
    arts_test_fail();
  }
  for (unsigned int k = 0; k < 2u; k++) {
    arts_shared_ptr_t h =
        atomic_exchange_explicit(&g_edt_cb[k], NULL, memory_order_acq_rel);
    arts_shared_release(&h);
    atomic_store_explicit(&g_rec[k], NULL, memory_order_relaxed);
  }
  if (r + 1u < g_rounds) {
    round_create(r + 1u);
    return;
  }
  if (arts_test_status() == 0) {
    printf("PASS: " HNAME ": %llu rounds, each acknowledgement's units after "
           "its landing or its relaunch\n",
           (unsigned long long)g_rounds);
  }
  arts_shutdown();
}

/* paramv: the round, the checker.  depv[0]: X, written; depv[1]: E's
 * satisfy.  F writes nothing: its release takes a version of its own once
 * E's release returned. */
static void f_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t chk = (arts_guid_t)paramv[1];
  atomic_store_explicit(&g_edt_cb[1],
                        arts_shared_copy(arts_current_edt->self_cb),
                        memory_order_release);
  long deadline = now_ms() + g_hold_ms;
  while (atomic_load_explicit(&g_e_released, memory_order_acquire) == 0) {
    if (now_ms() > deadline) {
      (void)atomic_fetch_add_explicit(&g_missed, 1u, memory_order_acq_rel);
      break;
    }
    nap();
  }
  arts_db_release(depv[0].guid);
  arts_edt_satisfy_slot(chk, 1, NULL_GUID, DB_MODE_SCALAR);
}

/* paramv: the round, the shape, F (NULL_GUID when the round has none), the
 * checker.  depv[0]: X, written. */
static void e_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[0];
  bool relaunch = paramv[1] != 0u;
  arts_guid_t f = (arts_guid_t)paramv[2];
  arts_guid_t chk = (arts_guid_t)paramv[3];
  atomic_store_explicit(&g_x, depv[0].guid, memory_order_relaxed);
  if (atomic_load_explicit(&g_cache, memory_order_relaxed) == NULL) {
    /* Rank 1's descriptor of X, which outlives every round: this EDT holds
     * the block. */
    arts_shared_ptr_t h = arts_route_table_lookup_db(depv[0].guid);
    struct arts_db_s *d = (struct arts_db_s *)arts_shared_get(h);
    atomic_store_explicit(&g_cache, d != NULL ? &d->cache : NULL,
                          memory_order_relaxed);
    arts_shared_release(&h);
  }
  atomic_store_explicit(&g_edt_cb[0],
                        arts_shared_copy(arts_current_edt->self_cb),
                        memory_order_relaxed);
  atomic_store_explicit(&g_relaunch, relaunch ? 1 : 0, memory_order_relaxed);
  atomic_store_explicit(&g_pushed, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_acks, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_looks, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_landed, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_relaunched, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_missed, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_bad, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_ver[0], UINT64_MAX, memory_order_relaxed);
  atomic_store_explicit(&g_ver[1], UINT64_MAX, memory_order_relaxed);
  atomic_store_explicit(&g_e_released, 0, memory_order_relaxed);
  atomic_store_explicit(&g_on, 1, memory_order_release);
  uint64_t *x = (uint64_t *)depv[0].ptr;
  for (unsigned int j = 0; x != NULL && j < WORDS; j++) {
    x[j] = (r << 8) | j;
  }
  if (relaunch) {
    arts_edt_satisfy_slot(f, 1, NULL_GUID, DB_MODE_SCALAR);
    /* F's body runs once F holds X: its hold is on the rank's word before
     * E's release. */
    long deadline = now_ms() + g_hold_ms;
    while (atomic_load_explicit(&g_edt_cb[1], memory_order_acquire) == NULL) {
      if (now_ms() > deadline) {
        (void)atomic_fetch_add_explicit(&g_missed, 1u, memory_order_acq_rel);
        break;
      }
      nap();
    }
  }
  arts_db_release(depv[0].guid);
  atomic_store_explicit(&g_e_released, 1, memory_order_release);
  arts_edt_satisfy_slot(chk, 0, NULL_GUID, DB_MODE_SCALAR);
}

static arts_guid_t g_block;

/* Round r on rank 1: the landed shape on even rounds, the relaunched one on
 * odd rounds. */
static void round_create(uint64_t r) {
  bool relaunch = (r & 1u) != 0u;
  uint64_t cp = r;
  arts_guid_t chk = arts_edt_create(
      checker, 1, &cp, relaunch ? 2u : 1u, NULL,
      &(arts_edt_hint_t){.rank = 1, .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t f = NULL_GUID;
  if (relaunch) {
    uint64_t fp[2] = {r, (uint64_t)chk};
    f = arts_edt_create(
        f_body, 2, fp, 2, NULL,
        &(arts_edt_hint_t){.rank = 1, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(g_block, f, 0, DB_MODE_RW);
  }
  uint64_t ep[4] = {r, relaunch ? 1u : 0u, (uint64_t)f, (uint64_t)chk};
  arts_guid_t e = arts_edt_create(
      e_body, 4, ep, 1, NULL,
      &(arts_edt_hint_t){.rank = 1, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(g_block, e, 0, DB_MODE_RW);
}

/* paramv[0]: X, created on rank 0 and passed on, so every rank names it. */
static void start(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  g_block = (arts_guid_t)paramv[0];
  round_create(0u);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() < 2u) {
    printf("FAIL: " HNAME ": needs two ranks\n");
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
  uint64_t xp = (uint64_t)x;
  (void)arts_edt_create(
      start, 1, &xp, 0, NULL,
      &(arts_edt_hint_t){.rank = 1, .worker = ARTS_HINT_ANY_WORKER});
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
