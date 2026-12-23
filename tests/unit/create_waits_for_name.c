/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* create_waits_for_name -- a create of a block homed on another rank whose
 * lease of the home's names of its size class holds none sleeps until a batch
 * of the home hands it one, and the home counts every name it hands out
 * against the asking rank before the batch leaves.
 *
 * Two ranks: rank 0 the home, rank 1 the creator.  No block takes a hold
 * (ARTS_DB_PROP_NO_ACQUIRE), so nothing is allocated for a block of any size.
 * Modes (the first argument):
 *   one     The 32 GiB class, of which rank 1 holds no share on two ranks:
 *           each of N serial creates asks the home for one name and sleeps
 *           until it comes.  The home answers each with a batch of exactly
 *           one name (the batch hook counts them), the names are distinct,
 *           and once every create arrived no name of the class is handed out
 *           and not created.
 *   burst   ARTS_DB_NAME_BATCH_HOLD=1.  The 4 GiB class, of which rank 1
 *           holds a share of k = 7: rank 1 takes its share in 7 creates, the
 *           fourth of which leaves fewer than half of it held and asks the
 *           home for more, whose answer the home holds.  Then W - 2 EDTs (W
 *           the rank's workers) create once each, find nothing held and
 *           sleep.  An EDT on rank 1 reads the lease until exactly W - 2
 *           creates wait and none of them returned, then has the home, which
 *           must hold exactly that one answer (a create that finds a request
 *           out sends none), open its hold: every waiting create returns
 *           once, every name is distinct, the home sent exactly two batches,
 *           the one ahead of need (k - 3 names, k less the three left held)
 *           and one its installer asked for the waiting creates the first
 *           did not serve, on top of a full share (k + W - 2 - (k - 3)
 *           names), and once every create arrived the home counts exactly k
 *           names handed to rank 1 and not created, what its lease holds.
 *           W must be at least 7, so the first batch serves only some of the
 *           waiting creates.
 *   refill  ARTS_DB_CREATE_HOLD=1, so rank 1's creates arrive at the home
 *           only once rank 1 opens its hold.  The 32 GiB class: W - 2 EDTs
 *           create C blocks each, so creates wait together and a batch
 *           carries several names.  The batch hook checks, on the home's
 *           thread that sent each batch and after it left, that the home's
 *           count of names handed to rank 1 and not created covers every
 *           name it handed rank 1 (the next batch's count may already be in
 *           it); once every batch left the count equals them; rank 1 then
 *           opens its hold, every create arrives and the count returns to 0.
 * Rank 1 then destroys every block it created, and an EDT on the home waits
 * until the home's destroy rounds began, one per block, and ended; in modes
 * one and refill no name is left handed out, so the home's teardown prints
 * no NAMES-INFO line.  An EDT on rank 1 also requires every create of the mode
 * to return within the bound, counted from the point after which the test
 * holds none of them back (the start; in burst the open).  Every poll is an
 * EDT that re-creates itself and fails the run at its bound.  Every EDT but
 * main_edt and the one that ends the run is in one group (what a member
 * creates joins it), and the run ends from an EDT that waits for the group,
 * after the home's verdict: so the end follows the completion of every EDT
 * but main_edt, the last instance of every poll included.
 *
 * Arguments: <mode> [bound ms] (20000).  Needs the injection hooks and the
 * landing count.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/db.h"
#include "arts/gas/db_lease.h"
#include "arts/gas/db_names.h"
#include "arts/gas/guid.h"
#include "arts/transport/net.h"
#include "arts/utils/stdatomic_compat.h"

#if !defined(ARTS_DEBUG_INJECTION) || !defined(ARTS_DEBUG_LANDING_BALANCE)
#error "create_waits_for_name needs the injection hooks and the landing count"
#endif

#define HOME 0u
#define CREATOR 1u
#define SIZE_32G ((uint64_t)32u << 30)
#define SIZE_4G ((uint64_t)4u << 30)
#define ONE_CREATES 8u
#define REFILL_EACH 3u
#define MAX_NAMES 128u

enum mode_e { MODE_ONE, MODE_BURST, MODE_REFILL };

static enum mode_e g_mode;
static unsigned int g_cls;
static long g_bound_ms = 20000L;

/* Rank 1: the names its creates returned, in the order they returned. */
static _Atomic(uint64_t) g_names[MAX_NAMES];
static _Atomic(unsigned int) g_named;
/* Rank 1, burst: the waiting creates that returned. */
static _Atomic(unsigned int) g_burst_returned;
/* Rank 0: the batch hook's record of the answers to rank 1 of the mode's
 * class. */
static _Atomic(uint64_t) g_batches;
static _Atomic(uint64_t) g_batch_max;
static _Atomic(uint64_t) g_handed;
static _Atomic(uint64_t) g_after;
static _Atomic(uint64_t) g_uncovered;
static _Atomic(uint64_t) g_uncovered_seen;
static _Atomic(uint64_t) g_uncovered_want;
/* Rank 0: the destroy rounds begun before any create; the verdict's figures,
 * set by the final check before its completion, which the end follows. */
static _Atomic(uint64_t) g_rounds_base;
static _Atomic(unsigned int) g_judged;
static _Atomic(uint64_t) g_pass_batches;
static _Atomic(uint64_t) g_pass_bmax;

static uint64_t mode_size(void) {
  return g_mode == MODE_BURST ? SIZE_4G : SIZE_32G;
}

static unsigned int mode_class(void) { return g_cls; }

static unsigned int burst_width(void) {
  return arts_get_workers_per_rank() - 2u;
}

/* The blocks rank 1 creates in the mode. */
static unsigned int mode_blocks(void) {
  switch (g_mode) {
  case MODE_ONE:
    return ONE_CREATES;
  case MODE_BURST:
    return 7u + burst_width();
  default:
    return burst_width() * REFILL_EACH;
  }
}

static const char *mode_name(void) {
  return g_mode == MODE_ONE ? "one" : g_mode == MODE_BURST ? "burst" : "refill";
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion_event;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

/* An EDT in `group` (NULL_GUID: the creator's current group). */
static arts_guid_t edt_in(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t group) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.group = group;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static arts_guid_t event_on(unsigned int rank, int32_t latch) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(latch);
  h.rank = rank;
  return arts_event_create(&h);
}

static void fail_and_end(void) {
  arts_test_fail();
  arts_shutdown();
}

/* The home's answers to rank 1 of the mode's class: their number and sizes,
 * and, after each left, whether the count of names handed to rank 1 and not
 * created covers every name handed.  Only the refill mode holds every create
 * of rank 1 back, so only there does that count never fall; a later batch's
 * count may already be in it. */
static void on_batch(unsigned int cls, unsigned int rank, uint32_t count,
                     int stage) {
  if (cls != mode_class() || rank != CREATOR) {
    return;
  }
  if (stage == ARTS_DB_NAME_BATCH_BEFORE_SEND) {
    atomic_fetch_add_explicit(&g_batches, 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_handed, count, memory_order_relaxed);
    uint64_t m = atomic_load_explicit(&g_batch_max, memory_order_relaxed);
    if (count > m) {
      atomic_store_explicit(&g_batch_max, count, memory_order_relaxed);
    }
    return;
  }
  if (g_mode == MODE_REFILL) {
    uint64_t want = atomic_load_explicit(&g_handed, memory_order_relaxed);
    uint64_t seen = arts_db_names_debug_refill_out(cls, rank);
    if (seen < want &&
        atomic_load_explicit(&g_uncovered, memory_order_relaxed) == 0u) {
      atomic_store_explicit(&g_uncovered_seen, seen, memory_order_relaxed);
      atomic_store_explicit(&g_uncovered_want, want, memory_order_relaxed);
      atomic_store_explicit(&g_uncovered, 1u, memory_order_relaxed);
    }
  }
  /* Release: a reader that counts this answer reads the check above. */
  atomic_fetch_add_explicit(&g_after, 1u, memory_order_release);
}

/* Rank 1: one create of the mode's class homed on rank 0, its name checked
 * and recorded. */
static arts_guid_t create_one(void) {
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = HOME;
  void *p = NULL;
  arts_guid_t g =
      arts_db_create(&p, mode_size(), ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
  if (g == NULL_GUID || p != NULL || arts_guid_get_rank(g) != HOME ||
      arts_db_start(g) != g ||
      (unsigned int)ARTS_GUID_DB_GET_SZHINT(g) != mode_class()) {
    arts_printf("FAIL: create_waits_for_name %s: a create returned %lu, not a "
                "start of class %u homed on rank 0 with no storage\n",
                mode_name(), (unsigned long)g, mode_class());
    fail_and_end();
    return NULL_GUID;
  }
  unsigned int at =
      atomic_fetch_add_explicit(&g_named, 1u, memory_order_relaxed);
  if (at < MAX_NAMES) {
    atomic_store_explicit(&g_names[at], (uint64_t)g, memory_order_relaxed);
  }
  return g;
}

/* Rank 0, re-creating itself: the home's destroy rounds began, one per block
 * rank 1 created, and ended; then the mode's verdict.  paramv: the clock at
 * the first poll. */
static void final_check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  uint64_t started = arts_db_destroy_rounds_started() -
                     atomic_load_explicit(&g_rounds_base, memory_order_relaxed);
  int64_t open = arts_db_destroy_rounds_outstanding();
  uint32_t out = arts_db_names_debug_refill_out(mode_class(), CREATOR);
  uint64_t want_out =
      g_mode == MODE_BURST ? arts_db_names_share(mode_class()) : 0u;
  if (started > mode_blocks() || out < want_out) {
    arts_printf("FAIL: create_waits_for_name %s: the home began %lu destroy "
                "rounds for %u blocks and counts %u names handed to rank 1 and "
                "not created, expected %lu\n",
                mode_name(), (unsigned long)started, mode_blocks(), out,
                (unsigned long)want_out);
    fail_and_end();
    return;
  }
  if (started != mode_blocks() || open != 0 || out != want_out) {
    if (now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: create_waits_for_name %s: window not reached: %lu of "
                  "%u destroy rounds began, %lld outstanding, %u names handed "
                  "to rank 1 and not created (expected %lu)\n",
                  mode_name(), (unsigned long)started, mode_blocks(),
                  (long long)open, out, (unsigned long)want_out);
      fail_and_end();
      return;
    }
    uint64_t pv[1] = {since};
    (void)edt_on(final_check, HOME, 1, pv, 0, NULL_GUID);
    return;
  }
  uint64_t batches = atomic_load_explicit(&g_batches, memory_order_relaxed);
  uint64_t bmax = atomic_load_explicit(&g_batch_max, memory_order_relaxed);
  if (g_mode == MODE_ONE && (batches != ONE_CREATES || bmax != 1u)) {
    arts_printf("FAIL: create_waits_for_name one: the home sent %lu batches "
                "of at most %lu names for %u serial creates, expected one "
                "batch of one name each\n",
                (unsigned long)batches, (unsigned long)bmax, ONE_CREATES);
    fail_and_end();
    return;
  }
  /* The request ahead of need left with thr - 1 of the share's k names held
   * and asked for the rest, k - thr + 1; it served that many of the waiting
   * creates, and its installer asked once more for the rest of them on top of
   * a full share. */
  uint64_t k = arts_db_names_share(mode_class());
  uint64_t first = k - (k + 1u) / 2u + 1u;
  if (g_mode == MODE_BURST &&
      (batches != 2u || bmax != k + burst_width() - first)) {
    arts_printf("FAIL: create_waits_for_name burst: the home sent %lu batches "
                "of at most %lu names, expected %lu ahead of need and then "
                "%lu for the waiting creates it did not serve\n",
                (unsigned long)batches, (unsigned long)bmax,
                (unsigned long)first,
                (unsigned long)(k + burst_width() - first));
    fail_and_end();
    return;
  }
  atomic_store_explicit(&g_pass_batches, batches, memory_order_relaxed);
  atomic_store_explicit(&g_pass_bmax, bmax, memory_order_relaxed);
  atomic_store_explicit(&g_judged, 1u, memory_order_relaxed);
}

/* Rank 0, once every EDT of the test completed: the verdict and the end. */
static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (atomic_load_explicit(&g_judged, memory_order_relaxed) == 0u) {
    arts_printf("FAIL: create_waits_for_name %s: every EDT completed before "
                "the home's verdict\n",
                mode_name());
    arts_test_fail();
  } else if (arts_test_status() == 0) {
    arts_printf(
        "PASS: create_waits_for_name %s: %u creates homed on rank 0 named by "
        "%lu batches (at most %lu names each), every name distinct, every "
        "round ended\n",
        mode_name(), mode_blocks(),
        (unsigned long)atomic_load_explicit(&g_pass_batches,
                                            memory_order_relaxed),
        (unsigned long)atomic_load_explicit(&g_pass_bmax,
                                            memory_order_relaxed));
  }
  arts_shutdown();
}

/* Rank 1, once every create returned: the names are distinct and no create
 * waits; then every block is destroyed by name and the home's final check
 * starts.  paramv: none */
static void names_check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int n = atomic_load_explicit(&g_named, memory_order_relaxed);
  if (n != mode_blocks()) {
    arts_printf("FAIL: create_waits_for_name %s: %u creates returned, %u "
                "made\n",
                mode_name(), n, mode_blocks());
    fail_and_end();
    return;
  }
  for (unsigned int i = 0; i < n; i++) {
    uint64_t a = atomic_load_explicit(&g_names[i], memory_order_relaxed);
    for (unsigned int j = i + 1u; j < n; j++) {
      if (a == atomic_load_explicit(&g_names[j], memory_order_relaxed)) {
        arts_printf("FAIL: create_waits_for_name %s: creates %u and %u were "
                    "given the same name %lu\n",
                    mode_name(), i, j, (unsigned long)a);
        fail_and_end();
        return;
      }
    }
  }
  uint64_t waiting = arts_db_lease_debug_waiters(HOME, mode_class());
  if (waiting != 0u) {
    arts_printf("FAIL: create_waits_for_name %s: every create returned, but "
                "the lease counts %lu waiting\n",
                mode_name(), (unsigned long)waiting);
    fail_and_end();
    return;
  }
  for (unsigned int i = 0; i < n; i++) {
    arts_db_destroy(
        (arts_guid_t)atomic_load_explicit(&g_names[i], memory_order_relaxed));
  }
  uint64_t pv[1] = {0u};
  (void)edt_on(final_check, HOME, 1, pv, 0, NULL_GUID);
}

/* Rank 1, re-creating itself until every create of the mode returned, from
 * the point after which the test holds none of them back.  paramv: the clock
 * at the first poll. */
static void returns_watch(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  unsigned int n = atomic_load_explicit(&g_named, memory_order_relaxed);
  if (n >= mode_blocks()) {
    return;
  }
  if (now_ms() - (long)since > g_bound_ms) {
    arts_printf("FAIL: create_waits_for_name %s: window not reached: %u of %u "
                "creates returned\n",
                mode_name(), n, mode_blocks());
    fail_and_end();
    return;
  }
  uint64_t pv[1] = {since};
  (void)edt_on(returns_watch, CREATOR, 1, pv, 0, NULL_GUID);
}

static void returns_watch_start(arts_guid_t group) {
  uint64_t pv[1] = {0u};
  (void)edt_in(returns_watch, CREATOR, 1, pv, 0, group);
}

/* --- one -------------------------------------------------------------- */

/* Rank 1: N serial creates, each of which finds nothing held. */
static void one_creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_db_names_share(mode_class()) != 0u) {
    arts_printf("FAIL: create_waits_for_name one: class %u has a share of %lu "
                "on %u ranks, expected none\n",
                mode_class(), (unsigned long)arts_db_names_share(mode_class()),
                arts_get_total_ranks());
    fail_and_end();
    return;
  }
  for (unsigned int i = 0; i < ONE_CREATES; i++) {
    if (create_one() == NULL_GUID) {
      return;
    }
  }
  (void)edt_on(names_check, CREATOR, 0, NULL, 0, NULL_GUID);
}

/* --- burst ------------------------------------------------------------ */

/* Rank 1: one create that finds nothing held, then the count of those that
 * returned. */
static void burst_creator(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (create_one() != NULL_GUID) {
    atomic_fetch_add_explicit(&g_burst_returned, 1u, memory_order_relaxed);
  }
}

/* Rank 0: once rank 1's W - 2 creates wait, the one answer the home holds,
 * then the open.  paramv: the clock at the first poll. */
static void burst_open(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  uint64_t held = arts_net_db_name_batches_held();
  if (held > 1u || (held == 0u && now_ms() - (long)since > g_bound_ms)) {
    arts_printf("FAIL: create_waits_for_name burst: %s: the home holds %lu "
                "answers to rank 1, expected the one to its request ahead of "
                "need\n",
                held == 0u ? "window not reached"
                           : "a waiting create asked again",
                (unsigned long)held);
    fail_and_end();
    return;
  }
  if (held == 0u) {
    uint64_t pv[1] = {since};
    (void)edt_on(burst_open, HOME, 1, pv, 0, NULL_GUID);
    return;
  }
  arts_net_db_name_batch_hold_open();
  returns_watch_start(NULL_GUID);
}

/* Rank 1, re-creating itself until exactly W - 2 creates wait on the lease
 * and none of them returned.  paramv: the event the home's opener waits on,
 * the clock at the first poll. */
static void burst_watch(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[1] != 0u ? paramv[1] : (uint64_t)now_ms();
  uint64_t waiting = arts_db_lease_debug_waiters(HOME, mode_class());
  unsigned int back =
      atomic_load_explicit(&g_burst_returned, memory_order_relaxed);
  if (waiting > burst_width() || back != 0u) {
    arts_printf("FAIL: create_waits_for_name burst: %lu creates wait and %u "
                "returned while the home holds its answer, expected %u "
                "waiting and none returned\n",
                (unsigned long)waiting, back, burst_width());
    fail_and_end();
    return;
  }
  if (waiting < burst_width()) {
    if (now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: create_waits_for_name burst: window not reached: %lu "
                  "of %u creates wait\n",
                  (unsigned long)waiting, burst_width());
      fail_and_end();
      return;
    }
    uint64_t pv[2] = {paramv[0], since};
    (void)edt_on(burst_watch, CREATOR, 2, pv, 0, NULL_GUID);
    return;
  }
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
}

/* Rank 1: the share, then the waiting creates and their watch. */
static void burst_setup(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int cls = mode_class();
  uint64_t k = arts_db_names_share(cls);
  if (k != 7u) {
    arts_printf("FAIL: create_waits_for_name burst: class %u has a share of "
                "%lu on %u ranks, expected 7\n",
                cls, (unsigned long)k, arts_get_total_ranks());
    fail_and_end();
    return;
  }
  for (unsigned int i = 0; i < k; i++) {
    arts_guid_t g = create_one();
    if (g == NULL_GUID) {
      return;
    }
    uint64_t slot = arts_db_name_slot(g);
    if (slot < CREATOR * k || slot >= (CREATOR + 1u) * k) {
      arts_printf("FAIL: create_waits_for_name burst: share create %u was "
                  "given slot %lu, outside rank 1's share [%lu, %lu)\n",
                  i, (unsigned long)slot, (unsigned long)(CREATOR * k),
                  (unsigned long)((CREATOR + 1u) * k));
      fail_and_end();
      return;
    }
  }
  arts_guid_t returned = event_on(CREATOR, (int32_t)burst_width());
  arts_guid_t check = edt_on(names_check, CREATOR, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(returned, check, 0, DB_MODE_SCALAR);
  for (unsigned int i = 0; i < burst_width(); i++) {
    (void)edt_on(burst_creator, CREATOR, 0, NULL, 0, returned);
  }
  arts_guid_t go = event_on(HOME, 1);
  uint64_t opv[1] = {0u};
  arts_guid_t op = edt_on(burst_open, HOME, 1, opv, 1, NULL_GUID);
  arts_add_dependence(go, op, 0, DB_MODE_SCALAR);
  uint64_t wpv[2] = {(uint64_t)go, 0u};
  (void)edt_on(burst_watch, CREATOR, 2, wpv, 0, NULL_GUID);
}

/* --- refill ----------------------------------------------------------- */

/* Rank 1: C creates in a row. */
static void refill_creator(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  for (unsigned int i = 0; i < REFILL_EACH; i++) {
    if (create_one() == NULL_GUID) {
      return;
    }
  }
}

/* Rank 0, re-creating itself after rank 1 opened its hold: every create
 * arrived, so no name is handed to rank 1 and not created.  paramv: the
 * clock at the first poll. */
static void refill_arrived(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  uint32_t out = arts_db_names_debug_refill_out(mode_class(), CREATOR);
  if (out != 0u) {
    if (now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: create_waits_for_name refill: window not reached: "
                  "%u names handed to rank 1 still not created after the "
                  "open\n",
                  out);
      fail_and_end();
      return;
    }
    uint64_t pv[1] = {since};
    (void)edt_on(refill_arrived, HOME, 1, pv, 0, NULL_GUID);
    return;
  }
  (void)edt_on(names_check, CREATOR, 0, NULL, 0, NULL_GUID);
}

/* Rank 1, once the home judged its batches: the open. */
static void refill_open(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_net_db_create_hold_open();
  uint64_t pv[1] = {0u};
  (void)edt_on(refill_arrived, HOME, 1, pv, 0, NULL_GUID);
}

/* Rank 0, re-creating itself until the hook ran after every batch it saw
 * sent: no answer left before its names were counted.  paramv: the clock at
 * the first poll. */
static void refill_judge(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  uint64_t after = atomic_load_explicit(&g_after, memory_order_acquire);
  uint64_t batches = atomic_load_explicit(&g_batches, memory_order_relaxed);
  if (after != batches) {
    if (now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: create_waits_for_name refill: window not reached: "
                  "%lu of %lu batches left\n",
                  (unsigned long)after, (unsigned long)batches);
      fail_and_end();
      return;
    }
    uint64_t pv[1] = {since};
    (void)edt_on(refill_judge, HOME, 1, pv, 0, NULL_GUID);
    return;
  }
  if (atomic_load_explicit(&g_uncovered, memory_order_relaxed) != 0u) {
    arts_printf("FAIL: create_waits_for_name refill: after a batch left the "
                "home counted %lu names handed to rank 1 and not created, "
                "having handed it %lu\n",
                (unsigned long)atomic_load_explicit(&g_uncovered_seen,
                                                    memory_order_relaxed),
                (unsigned long)atomic_load_explicit(&g_uncovered_want,
                                                    memory_order_relaxed));
    fail_and_end();
    return;
  }
  uint64_t handed = atomic_load_explicit(&g_handed, memory_order_relaxed);
  uint32_t out = arts_db_names_debug_refill_out(mode_class(), CREATOR);
  if (handed != mode_blocks() || out != mode_blocks() || batches < 2u) {
    arts_printf("FAIL: create_waits_for_name refill: the home handed rank 1 "
                "%lu names in %lu batches and counts %u not created, "
                "expected %u names, all not created, in more than one batch\n",
                (unsigned long)handed, (unsigned long)batches, out,
                mode_blocks());
    fail_and_end();
    return;
  }
  (void)edt_on(refill_open, CREATOR, 0, NULL, 0, NULL_GUID);
}

/* Rank 1, once every create returned with its message held. */
static void refill_held(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t held = arts_net_db_creates_held();
  if (held != mode_blocks()) {
    arts_printf("FAIL: create_waits_for_name refill: rank 1 holds %lu "
                "creates, made %u\n",
                (unsigned long)held, mode_blocks());
    fail_and_end();
    return;
  }
  uint64_t pv[1] = {0u};
  (void)edt_on(refill_judge, HOME, 1, pv, 0, NULL_GUID);
}

static void refill_setup(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_guid_t done = event_on(CREATOR, (int32_t)burst_width());
  arts_guid_t h = edt_on(refill_held, CREATOR, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(done, h, 0, DB_MODE_SCALAR);
  for (unsigned int i = 0; i < burst_width(); i++) {
    (void)edt_on(refill_creator, CREATOR, 0, NULL, 0, done);
  }
}

/* --- start ------------------------------------------------------------ */

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != HOME ||
      arts_get_workers_per_rank() < 7u ||
      burst_width() * REFILL_EACH > MAX_NAMES) {
    arts_printf("FAIL: create_waits_for_name needs two ranks of 7 to %u "
                "workers, main on rank 0\n",
                MAX_NAMES / REFILL_EACH + 2u);
    fail_and_end();
    return;
  }
  atomic_store_explicit(&g_rounds_base, arts_db_destroy_rounds_started(),
                        memory_order_relaxed);
  /* The test's group: every EDT below and every EDT they create. */
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  switch (g_mode) {
  case MODE_ONE:
    (void)edt_in(one_creator, CREATOR, 0, NULL, 0, group);
    returns_watch_start(group);
    break;
  case MODE_BURST:
    (void)edt_in(burst_setup, CREATOR, 0, NULL, 0, group);
    break;
  default:
    (void)edt_in(refill_setup, CREATOR, 0, NULL, 0, group);
    returns_watch_start(group);
    break;
  }
  arts_guid_t f = edt_on(finish, HOME, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  const char *m = argc > 1 ? argv[1] : "";
  if (strcmp(m, "one") == 0) {
    g_mode = MODE_ONE;
  } else if (strcmp(m, "burst") == 0) {
    g_mode = MODE_BURST;
  } else if (strcmp(m, "refill") == 0) {
    g_mode = MODE_REFILL;
  } else {
    arts_printf("FAIL: create_waits_for_name: mode one, burst or refill\n");
    return 1;
  }
  if (argc > 2) {
    g_bound_ms = strtol(argv[2], NULL, 10);
  }
  g_cls = (unsigned int)arts_db_szhint_encode(mode_size());
  arts_db_name_batch_hook = on_batch;
  return arts_rt(argc, argv);
}
