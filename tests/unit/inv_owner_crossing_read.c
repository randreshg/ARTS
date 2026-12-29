/* SPDX-License-Identifier: Apache-2.0
 *
 * A read that crosses a migration of the write grant under INV with the OWNER
 * read source (whitebox, through the block's reader-list steps).  The home
 * redirects a read to the rank its holder word names, with the word's number;
 * that holder records the reader in its list, then loads its writer count: it
 * serves on a non-zero count and, once its count reached the zero edge that
 * ships the grant, bounces the read back to the home echoing the number.  The
 * home redirects a bounce of an earlier tenure at once and holds one of the
 * current tenure until the CONFIRM of the shipment under way, whose drain
 * redirects it to the new holder.
 *
 * X is homed on rank 0.  Each round a writer on rank 1 takes X's grant and
 * writes X's words, so rank 1 holds the grant with no writer running; a reader
 * on rank 0 then finds neither a copy nor the grant on its rank and its fetch
 * is redirected to rank 1.  The block's steps are held on rank 1 (the hook
 * records each step in a word of its own process and holds; it calls no
 * runtime entry), and an observer EDT of rank 1 that sees a step word (it
 * re-creates itself while the word is unset) issues the next operation, a
 * satisfy of a writer on rank 0 whose write acquire makes the home revoke rank
 * 1: the GRANT_INVALIDATE leaves the home only after the step fired, so it
 * reaches rank 1 as a completion of its own, which the other progress thread
 * dispatches.  The shape (the program's first argument):
 *   crossing    the reader's bit before the ship: the redirect is held after
 *               its bit was set and before its load, until rank 1's writer
 *               count reads 0; the load then reads 0 and the read bounces,
 *               its bit having ridden the ship's exchange;
 *   after_ship  the ship before the bit: the redirect is held on entry until
 *               rank 1's ship exchanged its list; the bit lands after the
 *               exchange, the load reads 0 and the read bounces;
 *   stale       X goes to rank 0 and back to rank 1: the redirect is held on
 *               entry until rank 1 shipped, then after its load read 0 until
 *               rank 1 holds the grant again with its install confirmed (the
 *               home's flip advanced the number twice since the redirect); the
 *               observer, seeing the bounce's step, satisfies a second writer
 *               on rank 1, whose request takes the grant back; the bounce then
 *               leaves echoing the first number, and the home redirects it at
 *               once;
 *   destroyed   the bounce meets a destroyed block: the redirect is held on
 *               entry until rank 1 shipped, then after its load read 0 until
 *               rank 1's cache of X is retired: once the reader and rank 0's
 *               writer completed, rank 0 destroys X, so the notice reaches
 *               rank 1 while the bounce is held there, and rank 0's own fetch,
 *               covered and still out, defers the round's last unit (the
 *               home rank's own request).  The bounce then finds no block at
 *               the home and is answered GONE, which closes the fetch and
 *               sends the deferred unit: the round ends.
 * The writers on rank 0 and the second one on rank 1 write nothing.
 *
 * Pass, per round: every hold opened on its condition (a hold that ends by
 * its bound fails the run), the steps fired as the shape states (crossing and
 * after_ship: the bounce, then on the home the hold and the drain or the
 * redirect at once; stale: the bounce, then the redirect at once), the reader
 * ran once and read the first writer's words, which the ship carried, and at
 * the home's redirect of the bounce rank 0's fetch was out with nobody parked
 * on it (rank 0's install served the reader parked on it: the cover), and that
 * fetch then closed (the DELIVER of the redirect the home sent the bounce on;
 * in destroyed, GONE: the home redirected nothing, and the destroy round
 * ended with no landing left on rank 0).
 * On two ranks the new owner is the reader's own rank, so no stale-copy oracle
 * is claimed here.  Each rank prints its step counts at the end.
 *
 * Every round's EDTs are members of one group, and each round's checks follow
 * that group and every check's completion, so the end follows every EDT's
 * completion.
 *
 * Arguments: shape, rounds, hold bound in ms.
 */
#if !defined(ARTS_VALIDITY_INV) || !defined(ARTS_READ_SOURCE_OWNER) ||         \
    !defined(ARTS_DEBUG_INJECTION)
#error "the reader list at the write grant's holder, with its step hook"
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
#include "arts/coherence/buffer.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/types.h"
#include "arts/gas/route_table.h"
#include "arts/utils/shared.h"

#define HNAME "inv_owner_crossing_read"
#define WORDS 8u
#define NSTEPS 9u

enum {
  SHAPE_CROSSING,
  SHAPE_AFTER_SHIP,
  SHAPE_STALE,
  SHAPE_DESTROYED,
  SHAPE_COUNT
};
static const char *const shape_name[SHAPE_COUNT] = {"crossing", "after_ship",
                                                    "stale", "destroyed"};
static const char *const step_name[NSTEPS] = {
    "REDIRECT_IN", "REDIRECT",      "BOUNCED",      "HELD",   "DRAINED",
    "STALE",       "ROUND_CLAIMED", "ROUND_PUSHED", "SHIPPED"};

static int g_shape = -1;
static uint64_t g_rounds = 8u;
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
  return 0x5C00000000000000ull | (r << 8) | word;
}

/* This rank's view of the current round's block, written by the round's
 * first EDT on the rank before any of the block's steps can fire here. */
static _Atomic(arts_guid_t) g_x;
static _Atomic(struct arts_db_s *) g_db; /* this rank's descriptor of X */
static _Atomic(unsigned int) g_cnt[NSTEPS];
static _Atomic(unsigned int) g_at[NSTEPS]; /* sequence of the first one */
static _Atomic(unsigned int) g_seq;
static _Atomic(unsigned int) g_holds_ok;  /* holds opened on condition */
static _Atomic(unsigned int) g_holds_out; /* holds ended by their bound */
static _Atomic(unsigned int) g_uncovered; /* a redirect met a parked chain */
static _Atomic(unsigned int) g_reads_ok;
static _Atomic(unsigned int) g_reads_bad;
static _Atomic(unsigned int) g_observer_late;
#ifdef ARTS_DEBUG_LANDING_BALANCE
/* Rank 0: the destroy rounds it started before the round's block existed. */
static uint64_t g_rounds_before;
#endif
/* Totals over the run, for the end's report. */
static _Atomic(unsigned int) g_total[NSTEPS];

static unsigned int ld(_Atomic(unsigned int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}

static void round_reset(arts_guid_t x, struct arts_db_s *db) {
  for (unsigned int i = 0; i < NSTEPS; i++) {
    atomic_store_explicit(&g_cnt[i], 0u, memory_order_relaxed);
    atomic_store_explicit(&g_at[i], 0u, memory_order_relaxed);
  }
  atomic_store_explicit(&g_holds_ok, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_holds_out, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_uncovered, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_reads_ok, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_reads_bad, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_observer_late, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_db, db, memory_order_relaxed);
  atomic_store_explicit(&g_x, x, memory_order_release);
}

static unsigned int writer_count(void) {
  struct arts_db_s *db = atomic_load_explicit(&g_db, memory_order_acquire);
  return atomic_load_explicit(&db->cache.writer_count, memory_order_acquire);
}

static bool shipped(void) { return ld(&g_cnt[ARTS_DB_INV_LIST_STEP_SHIPPED]); }
static bool count_zero(void) { return writer_count() == 0u; }
/* The grant held again, its install confirmed: the count positive, which the
 * unconfirmed marker keeps it from reading until the CONFIRM_ACK. */
static bool held_confirmed(void) { return (int)writer_count() > 0; }
/* This rank's descriptor of X retired (its control block's tag cleared), read
 * while the held handler's resolve still pins the descriptor. */
static bool retired_here(void) {
  struct arts_db_s *db = atomic_load_explicit(&g_db, memory_order_acquire);
  return arts_shared_tag(db->self_cb) == 0u;
}

static void hold(bool (*ready)(void)) {
  long deadline = now_ms() + g_hold_ms;
  while (!ready()) {
    if (now_ms() > deadline) {
      (void)atomic_fetch_add_explicit(&g_holds_out, 1u, memory_order_acq_rel);
      return;
    }
    nap();
  }
  (void)atomic_fetch_add_explicit(&g_holds_ok, 1u, memory_order_acq_rel);
}

/* At the home's redirect of a bounce, the reader's fetch on rank 0 must be
 * out with nobody parked on it: the install's cover served the reader. */
static void check_covered(void) {
  struct arts_db_s *db = atomic_load_explicit(&g_db, memory_order_acquire);
  uint64_t s = atomic_load_explicit(&db->cache.cache_state,
                                    memory_order_acquire);
  if (INV_CACHE_INFLIGHT(s) == 0u || INV_CACHE_HEAD_RO(s) != 0u) {
    (void)atomic_fetch_add_explicit(&g_uncovered, 1u, memory_order_acq_rel);
  }
}

static void list_hook(arts_guid_t db, unsigned int step) {
  if (step >= NSTEPS ||
      db != atomic_load_explicit(&g_x, memory_order_acquire)) {
    return;
  }
  unsigned int seq =
      atomic_fetch_add_explicit(&g_seq, 1u, memory_order_acq_rel) + 1u;
  unsigned int k =
      atomic_fetch_add_explicit(&g_cnt[step], 1u, memory_order_acq_rel);
  (void)atomic_fetch_add_explicit(&g_total[step], 1u, memory_order_relaxed);
  if (k == 0u) {
    atomic_store_explicit(&g_at[step], seq, memory_order_release);
  }
  if (arts_get_current_rank() == 1u) {
    switch (step) {
    case ARTS_DB_INV_LIST_STEP_REDIRECT_IN:
      if (k == 0u && g_shape != SHAPE_CROSSING) {
        hold(shipped);
      }
      return;
    case ARTS_DB_INV_LIST_STEP_REDIRECT:
      if (k == 0u && g_shape == SHAPE_CROSSING) {
        hold(count_zero);
      }
      return;
    case ARTS_DB_INV_LIST_STEP_BOUNCED:
      if (k == 0u && g_shape == SHAPE_STALE) {
        hold(held_confirmed);
      } else if (k == 0u && g_shape == SHAPE_DESTROYED) {
        hold(retired_here);
      }
      return;
    default:
      return;
    }
  }
  if (step == ARTS_DB_INV_LIST_STEP_DRAINED ||
      step == ARTS_DB_INV_LIST_STEP_STALE) {
    check_covered();
  }
}

static void bad(uint64_t r, const char *what) {
  printf("FAIL: " HNAME " %s round %llu rank %u: %s\n", shape_name[g_shape],
         (unsigned long long)r, arts_get_current_rank(), what);
  arts_test_fail();
}

static void round_create(uint64_t r, arts_guid_t prev_done);

/* Waits, bounded, for a rank's own record of the round to be complete. */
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

static unsigned int holds_of_shape(void) {
  return g_shape == SHAPE_STALE || g_shape == SHAPE_DESTROYED ? 2u : 1u;
}

static bool rank1_done(void) {
  unsigned int redirects = g_shape == SHAPE_STALE ? 2u : 1u;
  return ld(&g_cnt[ARTS_DB_INV_LIST_STEP_REDIRECT]) >= redirects &&
         ld(&g_cnt[ARTS_DB_INV_LIST_STEP_BOUNCED]) >= 1u &&
         ld(&g_cnt[ARTS_DB_INV_LIST_STEP_SHIPPED]) >= 1u &&
         ld(&g_holds_ok) + ld(&g_holds_out) >= holds_of_shape();
}

static bool rank0_done(void) {
#ifdef ARTS_DEBUG_LANDING_BALANCE
  if (g_shape == SHAPE_DESTROYED) {
    /* X's descriptor is gone with its round: read only the counts. */
    return arts_db_destroy_rounds_started() == g_rounds_before + 1u &&
           arts_db_destroy_rounds_outstanding() == 0 &&
           arts_db_landings_outstanding() == 0 &&
           ld(&g_reads_ok) + ld(&g_reads_bad) >= 1u;
  }
#endif
  struct arts_db_s *db = atomic_load_explicit(&g_db, memory_order_acquire);
  uint64_t s = atomic_load_explicit(&db->cache.cache_state,
                                    memory_order_acquire);
  return INV_CACHE_INFLIGHT(s) == 0u &&
         (ld(&g_cnt[ARTS_DB_INV_LIST_STEP_DRAINED]) +
          ld(&g_cnt[ARTS_DB_INV_LIST_STEP_STALE])) >= 1u &&
         ld(&g_reads_ok) + ld(&g_reads_bad) >= 1u;
}

static void print_totals(void) {
  printf(HNAME " %s rank %u steps:", shape_name[g_shape],
         arts_get_current_rank());
  for (unsigned int i = 0; i < NSTEPS; i++) {
    printf(" %s=%u", step_name[i], ld(&g_total[i]));
  }
  printf("\n");
}

/* Rank 1's check, after the round's group.  paramv: the round. */
static void check1(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t r = paramv[0];
  if (!wait_for(rank1_done)) {
    bad(r, "rank 1's steps of the round did not all fire");
  }
  unsigned int redirects = g_shape == SHAPE_STALE ? 2u : 1u;
  unsigned int holds = holds_of_shape();
  if (ld(&g_holds_out) != 0u || ld(&g_holds_ok) != holds) {
    bad(r, "a hold ended by its bound, not on its condition");
  }
  if (ld(&g_cnt[ARTS_DB_INV_LIST_STEP_REDIRECT_IN]) != redirects ||
      ld(&g_cnt[ARTS_DB_INV_LIST_STEP_REDIRECT]) != redirects) {
    bad(r, "the holder handled another number of redirects than the shape "
           "sends it");
  }
  if (ld(&g_cnt[ARTS_DB_INV_LIST_STEP_BOUNCED]) != 1u) {
    bad(r, "the redirect that met the shipped grant did not bounce exactly "
           "once");
  }
  if (ld(&g_cnt[ARTS_DB_INV_LIST_STEP_SHIPPED]) != 1u) {
    bad(r, "rank 1 shipped the grant another number of times than once");
  }
  unsigned int at_bit = ld(&g_at[ARTS_DB_INV_LIST_STEP_REDIRECT]);
  unsigned int at_ship = ld(&g_at[ARTS_DB_INV_LIST_STEP_SHIPPED]);
  if (g_shape == SHAPE_CROSSING && !(at_bit != 0u && at_bit < at_ship)) {
    bad(r, "the reader's bit was not set before the ship's exchange");
  }
  if (g_shape != SHAPE_CROSSING && !(at_ship != 0u && at_ship < at_bit)) {
    bad(r, "the ship's exchange did not come before the reader's bit");
  }
  if (r + 1u == g_rounds) {
    print_totals();
  }
}

/* Rank 0's watch of the round, a member of its group, after the reader's
 * completion: rank 0's fetch must close and the home must have redirected the
 * bounce within the bound.  A run where that never comes (a bounce held for a
 * CONFIRM that will not come leaves rank 0's fetch out, and a later round's
 * INVALIDATE then owes its ack to that fetch, so the group never fires) ends
 * here with the round's verdict instead of at the time limit.  paramv: the
 * round. */
static void watch0(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t r = paramv[0];
  long deadline = now_ms() + 4L * g_hold_ms;
  while (!rank0_done()) {
    if (now_ms() > deadline) {
      printf(HNAME " %s round %llu: HELD=%u DRAINED=%u STALE=%u\n",
             shape_name[g_shape], (unsigned long long)r,
             ld(&g_cnt[ARTS_DB_INV_LIST_STEP_HELD]),
             ld(&g_cnt[ARTS_DB_INV_LIST_STEP_DRAINED]),
             ld(&g_cnt[ARTS_DB_INV_LIST_STEP_STALE]));
      bad(r, ld(&g_cnt[ARTS_DB_INV_LIST_STEP_HELD]) != 0u &&
                     ld(&g_cnt[ARTS_DB_INV_LIST_STEP_DRAINED]) == 0u
                 ? "the bounce was held and never drained: rank 0's fetch "
                   "stays out"
                 : g_shape == SHAPE_DESTROYED
                     ? "the destroy round did not end, or a landing stayed "
                       "out on rank 0"
                     : "rank 0's fetch did not close, or the home never "
                       "redirected the bounce");
      arts_shutdown();
      return;
    }
    nap();
  }
}

/* Rank 0's check, after rank 1's and after the previous round's check.
 * paramv: the round, this check's completion event. */
static void check0(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t r = paramv[0];
  if (!wait_for(rank0_done)) {
    bad(r, "rank 0's fetch did not close, or the home never redirected the "
           "bounce");
  }
  unsigned int held = ld(&g_cnt[ARTS_DB_INV_LIST_STEP_HELD]);
  unsigned int drained = ld(&g_cnt[ARTS_DB_INV_LIST_STEP_DRAINED]);
  unsigned int stale = ld(&g_cnt[ARTS_DB_INV_LIST_STEP_STALE]);
  bool steps_ok =
      g_shape == SHAPE_STALE
          ? (stale == 1u && held == 0u && drained == 0u)
      : g_shape == SHAPE_DESTROYED
          ? (stale == 0u && held == 0u && drained == 0u)
          : ((held == 1u && drained == 1u && stale == 0u) ||
             (held == 0u && drained == 0u && stale == 1u));
  if (!steps_ok) {
    printf(HNAME " %s round %llu: HELD=%u DRAINED=%u STALE=%u\n",
           shape_name[g_shape], (unsigned long long)r, held, drained, stale);
    bad(r, g_shape == SHAPE_STALE
               ? "a bounce of an earlier tenure was not redirected at once"
           : g_shape == SHAPE_DESTROYED
               ? "the home handled a bounce of a destroyed block"
               : "the bounce was neither held and drained nor redirected at "
                 "once");
  }
  if (ld(&g_uncovered) != 0u) {
    bad(r, "the home redirected the bounce while rank 0's fetch had a reader "
           "parked on it, or had no fetch out");
  }
  if (ld(&g_reads_ok) != 1u || ld(&g_reads_bad) != 0u) {
    bad(r, "the reader did not run exactly once on the words the first writer "
           "wrote");
  }
  printf(HNAME " %s round %llu: HELD=%u DRAINED=%u STALE=%u\n",
         shape_name[g_shape], (unsigned long long)r, held, drained, stale);
  if (r + 1u < g_rounds) {
    round_create(r + 1u, (arts_guid_t)paramv[1]);
    return;
  }
  print_totals();
  if (arts_test_status() == 0) {
    printf("PASS: " HNAME " %s: %llu rounds\n", shape_name[g_shape],
           (unsigned long long)g_rounds);
  }
  arts_shutdown();
}

/* The first writer on rank 1.  paramv: the round.  depv[0]: X, written. */
static void writer1(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[0];
  arts_guid_t x = depv[0].guid;
  uint64_t *w = (uint64_t *)depv[0].ptr;
  arts_shared_ptr_t h = arts_route_table_lookup_db(x);
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  arts_shared_release(&h);
  if (db == NULL || w == NULL) {
    bad(r, "rank 1's writer holds X with no descriptor or no bytes");
    return;
  }
  round_reset(x, db);
  for (unsigned int j = 0; j < WORDS; j++) {
    w[j] = tag(r, j);
  }
}

/* The reader on rank 0.  paramv: the round.  depv[0]: X, read; depv[1]: the
 * observer's start. */
static void reader0(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[0];
  const uint64_t *x = (const uint64_t *)depv[0].ptr;
  bool ok = x != NULL;
  for (unsigned int j = 0; ok && j < WORDS; j++) {
    ok = x[j] == tag(r, j);
  }
  (void)atomic_fetch_add_explicit(ok ? &g_reads_ok : &g_reads_bad, 1u,
                                  memory_order_acq_rel);
}

/* A writer that takes the grant and writes nothing.  depv[0]: X, written;
 * depv[1]: the observer's satisfy. */
static void writer_quiet(uint32_t paramc, const uint64_t *paramv,
                         uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

static bool observed(unsigned int step) { return ld(&g_cnt[step]) != 0u; }

/* Rank 1's observer.  paramv: the round, the phase (0: the first writer on
 * rank 0 is due; 1: the second writer on rank 1 is due), rank 0's writer,
 * rank 1's second writer, the deadline (this rank's clock, ms).  It satisfies
 * the writer once its step word is set, and re-creates itself while it is
 * not; past the deadline it satisfies anyway and the round fails. */
static void observer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t r = paramv[0];
  uint64_t phase = paramv[1];
  unsigned int want =
      phase == 1u ? ARTS_DB_INV_LIST_STEP_BOUNCED
      : g_shape == SHAPE_CROSSING ? ARTS_DB_INV_LIST_STEP_REDIRECT
                                  : ARTS_DB_INV_LIST_STEP_REDIRECT_IN;
  bool late = now_ms() > (long)paramv[4];
  if (!observed(want) && !late) {
    arts_edt_create(
        observer, 5, paramv, 0u, NULL,
        &(arts_edt_hint_t){.rank = 1, .worker = ARTS_HINT_ANY_WORKER});
    return;
  }
  if (late) {
    (void)atomic_fetch_add_explicit(&g_observer_late, 1u,
                                    memory_order_acq_rel);
    bad(r, "the observer's step never fired");
  }
  arts_guid_t next = (arts_guid_t)(phase == 1u ? paramv[3] : paramv[2]);
  arts_edt_satisfy_slot(next, 1, NULL_GUID, DB_MODE_SCALAR);
  if (phase == 0u && g_shape == SHAPE_STALE) {
    uint64_t p[5] = {r, 1u, paramv[2], paramv[3],
                     (uint64_t)(now_ms() + 4L * g_hold_ms)};
    arts_edt_create(
        observer, 5, p, 0u, NULL,
        &(arts_edt_hint_t){.rank = 1, .worker = ARTS_HINT_ANY_WORKER});
  }
}

/* The observer's first instance, after the first writer's completion; it
 * then lets the reader start, so the reader's fetch, and so the redirect the
 * hook holds, leave rank 0 only after the observer runs on rank 1: nothing
 * the observer needs can then be behind the held redirect in a dispatch
 * batch.  paramv: the round, rank 0's writer, rank 1's second writer, the
 * reader.  depv[0]: that completion. */
static void observer_start(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t p[5] = {paramv[0], 0u, paramv[1], paramv[2],
                   (uint64_t)(now_ms() + 4L * g_hold_ms)};
  arts_edt_create(
      observer, 5, p, 0u, NULL,
      &(arts_edt_hint_t){.rank = 1, .worker = ARTS_HINT_ANY_WORKER});
  arts_edt_satisfy_slot((arts_guid_t)paramv[3], 1, NULL_GUID, DB_MODE_SCALAR);
}

/* Rank 0's destroyer, after the reader's and rank 0's writer's completions:
 * no hold of X is left.  paramv: X. */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
}

static arts_guid_t latch1(void) {
  return arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
}

/* Round r, from rank 0; its check also follows the completion prev_done
 * names (the previous round's check), so the end follows every check's
 * completion. */
static void round_create(uint64_t r, arts_guid_t prev_done) {
  void *p = NULL;
  arts_guid_t x =
      arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  memset(p, 0, WORDS * sizeof(uint64_t));
  arts_db_release(x);
  arts_shared_ptr_t h = arts_route_table_lookup_db(x);
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  arts_shared_release(&h);
  if (db == NULL) {
    bad(r, "X's home descriptor is not installed");
    arts_shutdown();
    return;
  }
  round_reset(x, db);
#ifdef ARTS_DEBUG_LANDING_BALANCE
  g_rounds_before = arts_db_destroy_rounds_started();
#endif

  arts_guid_t group = latch1();
  arts_guid_t w1_done = latch1();
  arts_guid_t c1_done = latch1();
  arts_guid_t c0_done = latch1();
  uint64_t rp = r;
  uint64_t cp[2] = {r, (uint64_t)c0_done};
  arts_guid_t c0 =
      arts_edt_create(check0, 2, cp, prev_done != NULL_GUID ? 2u : 1u, NULL,
                      &(arts_edt_hint_t){.rank = 0,
                                         .completion_event = c0_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t c1 =
      arts_edt_create(check1, 1, &rp, 1u, NULL,
                      &(arts_edt_hint_t){.rank = 1,
                                         .completion_event = c1_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t w1 =
      arts_edt_create(writer1, 1, &rp, 1u, NULL,
                      &(arts_edt_hint_t){.rank = 1,
                                         .group = group,
                                         .completion_event = w1_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t r0_done = latch1();
  arts_guid_t r0 =
      arts_edt_create(reader0, 1, &rp, 2u, NULL,
                      &(arts_edt_hint_t){.rank = 0,
                                         .group = group,
                                         .completion_event = r0_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t wa = arts_edt_create(
      watch0, 1, &rp, 1u, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .group = group, .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t w0_done = latch1();
  arts_guid_t w0 =
      arts_edt_create(writer_quiet, 0, NULL, 2u, NULL,
                      &(arts_edt_hint_t){.rank = 0,
                                         .group = group,
                                         .completion_event = w0_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  if (g_shape == SHAPE_DESTROYED) {
    uint64_t xp = (uint64_t)x;
    arts_guid_t dx = arts_edt_create(
        destroyer, 1, &xp, 2u, NULL,
        &(arts_edt_hint_t){
            .rank = 0, .group = group, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(r0_done, dx, 0, DB_MODE_SCALAR);
    arts_add_dependence(w0_done, dx, 1, DB_MODE_SCALAR);
  }
  arts_guid_t w2 = NULL_GUID;
  if (g_shape == SHAPE_STALE) {
    w2 = arts_edt_create(writer_quiet, 0, NULL, 2u, NULL,
                         &(arts_edt_hint_t){.rank = 1,
                                            .group = group,
                                            .worker = ARTS_HINT_ANY_WORKER});
  }
  uint64_t op[4] = {r, (uint64_t)w0, (uint64_t)w2, (uint64_t)r0};
  arts_guid_t o1 = arts_edt_create(
      observer_start, 4, op, 1u, NULL,
      &(arts_edt_hint_t){
          .rank = 1, .group = group, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, c1, 0, DB_MODE_SCALAR);
  arts_add_dependence(c1_done, c0, 0, DB_MODE_SCALAR);
  if (prev_done != NULL_GUID) {
    arts_add_dependence(prev_done, c0, 1, DB_MODE_SCALAR);
  }
  arts_add_dependence(x, r0, 0, DB_MODE_RO);
  arts_add_dependence(w1_done, o1, 0, DB_MODE_SCALAR);
  arts_add_dependence(r0_done, wa, 0, DB_MODE_SCALAR);
  arts_add_dependence(x, w0, 0, DB_MODE_RW);
  if (g_shape == SHAPE_STALE) {
    arts_add_dependence(x, w2, 0, DB_MODE_RW);
  }
  /* The first writer's dependence starts the round, so it is the last message
   * this EDT sends rank 1: a message sent after it could follow the redirect
   * the hook holds in that progress thread's dispatch batch, and the second
   * writer's dependence there would keep the grant from coming back. */
  arts_add_dependence(x, w1, 0, DB_MODE_RW);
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
    for (int s = 0; s < SHAPE_COUNT; s++) {
      if (strcmp(argv[1], shape_name[s]) == 0) {
        g_shape = s;
      }
    }
  }
  if (argc > 2) {
    g_rounds = strtoull(argv[2], NULL, 10);
  }
  if (argc > 3) {
    g_hold_ms = strtol(argv[3], NULL, 10);
  }
#ifndef ARTS_DEBUG_LANDING_BALANCE
  if (g_shape == SHAPE_DESTROYED) {
    printf("FAIL: " HNAME ": the destroyed shape reads the landing count\n");
    return 1;
  }
#endif
  if (g_shape < 0 || g_rounds == 0u || g_hold_ms <= 0L) {
    printf("FAIL: " HNAME ": give <crossing|after_ship|stale|destroyed> "
           "<rounds> <hold ms>\n");
    return 1;
  }
  arts_db_inv_list_step_hook = list_hook;
  return arts_rt(argc, argv);
}
