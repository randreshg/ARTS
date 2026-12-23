/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_read_parked_under_write_turn — on EXCL a rank that holds the write
 * permission serves all its local EDTs, readers and writers, while every
 * other rank waits: a reader parked on its rank's read request when that
 * rank's write permission arrives is served by it.  The read request itself
 * is closed by its own answer.
 *
 * One block, B, homed on rank H (0).  What follows is the retention's:
 *
 * PURGE: the reader's rank is rank A (1), so the census tells a serve by the
 * write permission, which came from the home, from a local hit.  On rank H,
 * main creates B, fills it and releases it, then starts W0 {B: RW} on rank H,
 * which holds rank H's write turn.  W0 starts T on rank A, which makes WC
 * {B: RW} ready and then RC {B: RO}: each acquire runs inside the call that
 * readies its EDT, so rank A's write request and its read request leave, and
 * RC parks on the read request.  W0 waits until the home's lock word, on its
 * own rank, counts both behind its turn (w = 2, r = 1), writes its range and
 * returns: its release ends rank H's turn, and the home grants the next
 * write turn to rank A, its read request still held behind it.  That grant
 * finds RC parked on rank A's read request and serves it with WC, both
 * holders of rank A's turn.  WC waits until RC ran, which proves RC was
 * served while WC held the turn: a runtime that left RC for the read request's
 * grant would hold it until the turn ended, after WC.  P on rank H, ready
 * once W0 completed, waits until the home shows rank A's turn granted with
 * the read request held (w = 1, r = 1), makes WD {B: RW} ready on rank H, whose
 * write request, run at the home inside that call, queues behind rank A's turn,
 * and tells rank A so through Y.  RC waits until WC's release has run and Y's
 * word is set, and requires rank A's cache word to show the write grant still
 * held, by RC alone, with the read request still out: the turn's end waits for
 * the covered reader, and so does the next queued writer, WD.  RC's release
 * ends the turn; WD's turn follows; the read request's grant, in the read phase
 * after WD, finds nobody on it and goes back at once, which a checker C on
 * rank A, ready once WD completed, finds as rank A's idle cache word (and,
 * on the CXL store, as the one fetch of rank A's write grant: a read grant
 * that finds nobody brings nothing).  RC reads the bytes the turn started
 * with: the creator's and W0's ranges.
 *
 * RETAIN: rank A's turn comes first.  On rank H, main creates B, fills it
 * and releases it, then starts W0 {B: RW} on rank A.  W0 holds B's write turn
 * and, while it holds it, makes WA {B: RW} ready: WA's write of B joins the
 * turn W0 holds, and WA's body then waits, holding the turn, for a flag that
 * X on rank A sets once T completed.  W0 then starts T on rank H.  T makes WC
 * {B: RW} ready and then RC {B: RO}; rank H is B's home, so rank H's write
 * request and then its read request run at the home inside T's body, in that
 * order and behind rank A's turn, whatever the timing, and RC parks on rank
 * H's read request.  T's completion readies X; WA writes a range of B and
 * returns, and rank A's release migrates B to rank H.  The migration's
 * DELIVER makes rank H the owner and serves WC and then RC, both holders
 * under the owner bit, before rank H's EXCL_CONFIRM leaves; that CONFIRM,
 * inline at the home, opens the read phase with rank H as the owner and
 * forwards rank H's read request, still out, to rank H itself, which answers
 * it in place, resuming nobody.  RC reads only ranges WC does not write, and
 * requires rank H's cache word to show rank H the owner and RC counted, a
 * holder.  What judges it: the census, in which RC is served by the
 * migration, which
 * came from rank A (remote), where an answer that resumed RC would count a
 * local hit, and, where it is captured, the one write permission on rank H
 * that served a parked reader; the runtime's fatal checks of an answer for no
 * request; and the latch, which counts RC, so a reader never served leaves
 * the run without an end.  When RC runs against the CONFIRM's flip is the
 * scheduler's: rank H is the home, so its CONFIRM runs inline in the
 * DELIVER's frame, and no order of the two is judged here.
 *
 * A latch counts every EDT but main and the final EDT {B: RO} on rank H,
 * which it readies: the final EDT checks B, destroys it and ends the run, so
 * the end follows every EDT's completion.
 *
 * The program is legal on both retentions: every wait in a body is for an
 * EDT that holds nothing it needs, or for a message, never for an
 * acquisition the waiter blocks, and each wait is bounded, its bound never
 * the verdict.
 *
 * The shape is the tree's retention's.  Needs two ranks.  The verdict: exit
 * status, PASS line, no FAIL line and no QUIESCENCE-DEBUG marker; where the
 * tree captures the acquisition census, the registration checks each rank's
 * record (under PURGE rank A's two acquisitions served by what came from the
 * home, under RETAIN rank H's writer and covered reader served by the
 * migration; and, where it is captured, one write permission that served a
 * parked reader).
 */

#include <stdint.h>
#include <time.h>

#include "arts.h"
#include "arts/utils/stdatomic_compat.h"
#include "../test_failure_status.h"

#include "arts/coherence/excl/types.h"
#include "arts/counter/Preamble.h"
#include "arts/gas/route_table.h"
#include "arts/utils/shared.h"

#include "../counter_rows.h"

#define B_WORDS 32u
#define SPAN 8u
#define RC_FIRST 0u
#define WA_FIRST 8u
#define WC_FIRST 16u
#define WD_FIRST 24u

#define S_MARK 0x5100u
#define WA_MARK 0xA100u
#define WC_MARK 0xC100u
#define WD_MARK 0xD100u

#define RANK_H 0u
#define RANK_A 1u
#define WAIT_MS 20000L

#ifdef ARTS_RETENTION_RETAIN
#define RETENTION "retain"
#else
#define RETENTION "purge"
#endif

static arts_guid_t latch_on(unsigned int rank, int32_t n) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(n);
  h.rank = rank;
  return arts_event_create(&h);
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion_event;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static uint64_t *storage(arts_edt_dep_t *dep, const char *who) {
  if (dep->ptr == NULL) {
    arts_printf("FAIL: db_read_parked_under_write_turn %s got no storage\n",
                who);
    arts_test_fail();
  }
  return (uint64_t *)dep->ptr;
}

static void check_range(const uint64_t *p, unsigned int first,
                        unsigned int count, uint64_t mark, const char *who,
                        const char *what) {
  for (unsigned int i = first; i < first + count; i++) {
    if (p[i] != mark + i) {
      arts_printf("FAIL: db_read_parked_under_write_turn %s read %s[%u] = "
                  "%#lx, expected %#lx\n",
                  who, what, i, (unsigned long)p[i],
                  (unsigned long)(mark + i));
      arts_test_fail();
    }
  }
}

static void fill(uint64_t *p, unsigned int first, unsigned int count,
                 uint64_t mark) {
  for (unsigned int i = first; i < first + count; i++) {
    p[i] = mark + i;
  }
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static void nap(void) {
  const struct timespec t = {.tv_sec = 0, .tv_nsec = 1000000L};
  (void)nanosleep(&t, NULL);
}

/* This rank's descriptor of B: the home's on rank H, the cache-only stub on
 * rank A.  NULL (and the run failed) when there is none. */
static struct arts_db_s *pin_db(arts_guid_t b, arts_shared_ptr_t *h,
                                const char *who) {
  *h = arts_route_table_lookup_db(b);
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(*h);
  if (db == NULL) {
    arts_printf("FAIL: db_read_parked_under_write_turn %s found no descriptor "
                "of B on rank %u\n",
                who, arts_get_current_rank());
    arts_test_fail();
  }
  return db;
}

#ifdef ARTS_RETENTION_PURGE
/* Rank A: set by RC once it ran and by Y once rank H's writer WD queued
 * behind rank A's turn (release); read by WC and RC (acquire). */
static _Atomic(int) g_rc_ran;
static _Atomic(int) g_wd_queued;

/* Waits, bounded, until the home's lock word, on this rank, counts w write
 * requests and r read requests; false (and the run failed) at the bound. */
static bool await_home_counts(arts_guid_t b, uint32_t w, uint32_t r,
                              const char *who, const char *what) {
  arts_shared_ptr_t h;
  struct arts_db_s *db = pin_db(b, &h, who);
  if (db == NULL) {
    return false;
  }
  long start = now_ms();
  for (;;) {
    uint64_t s = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    if (EXCL_STATE_W(s) == w && EXCL_STATE_R(s) == r) {
      break;
    }
    if (now_ms() - start > WAIT_MS) {
      arts_shared_release(&h);
      arts_printf("FAIL: db_read_parked_under_write_turn %s: the home never "
                  "showed %s within %ld ms (word=%llx)\n",
                  who, what, WAIT_MS, (unsigned long long)s);
      arts_test_fail();
      arts_shutdown();
      return false;
    }
    nap();
  }
  arts_shared_release(&h);
  return true;
}

/* Waits, bounded, for a flag of this rank; false (and the run failed) at the
 * bound. */
static bool await_flag(_Atomic(int) *flag, const char *who, const char *what) {
  long start = now_ms();
  while (atomic_load_explicit(flag, memory_order_acquire) == 0) {
    if (now_ms() - start > WAIT_MS) {
      arts_printf("FAIL: db_read_parked_under_write_turn %s: %s within %ld "
                  "ms\n",
                  who, what, WAIT_MS);
      arts_test_fail();
      arts_shutdown();
      return false;
    }
    nap();
  }
  return true;
}

/* runs on rank H. depv: B (RW) */
static void wd(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
               arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  uint64_t *b = storage(&depv[0], "WD");
  if (b != NULL) {
    fill(b, WD_FIRST, SPAN, WD_MARK);
  }
}

/* runs on rank A, once WD's request queued behind rank A's turn */
static void y_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_wd_queued, 1, memory_order_release);
}

/* runs on rank A once WD completed: the read request's grant, after WD's
 * turn, found nobody on it and went back, leaving rank A's word idle; on the
 * CXL store rank A fetched once, for its write grant.  paramv: B */
static void c_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_shared_ptr_t h;
  struct arts_db_s *db = pin_db((arts_guid_t)paramv[0], &h, "C");
  if (db == NULL) {
    return;
  }
  long start = now_ms();
  uint64_t s;
  while ((s = atomic_load_explicit(&db->cache.cache_state,
                                   memory_order_acquire)) != 0u) {
    if (now_ms() - start > WAIT_MS) {
      arts_printf("FAIL: db_read_parked_under_write_turn C: rank %u's read "
                  "request was not closed by its grant, which found nobody, "
                  "within %ld ms (word=%llx)\n",
                  RANK_A, WAIT_MS, (unsigned long long)s);
      arts_test_fail();
      break;
    }
    nap();
  }
  arts_shared_release(&h);
#if defined(ARTS_USE_CXL) && ENABLE_NUM_CXL_FLUSH_CONSUMER
  /* A fetch is one consumer flush of the block's store. */
  uint64_t fetches = arts_test_counter_sum(NUM_CXL_FLUSH_CONSUMER);
  if (fetches != 1u) {
    arts_printf("FAIL: db_read_parked_under_write_turn C: rank %u fetched B "
                "%llu times, expected once (its write grant; the read grant "
                "that found nobody brings nothing)\n",
                RANK_A, (unsigned long long)fetches);
    arts_test_fail();
  }
#endif
}

/* runs on rank H once W0 completed.  depv: W0's completion.  paramv: B,
 * latch */
static void p_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t b = (arts_guid_t)paramv[0];
  arts_guid_t latch = (arts_guid_t)paramv[1];
  /* Rank H's turn came back and rank A's was granted, its read request held
   * behind it. */
  if (!await_home_counts(b, 1u, 1u, "P",
                         "rank A's turn granted with its read request "
                         "held")) {
    return;
  }
  /* WD's acquire runs inside this call: its write request, at the home on
   * this rank, queues behind rank A's turn.  WD's completion readies C. */
  arts_guid_t wd_done = latch_on(RANK_H, 1);
  arts_guid_t w = edt_on(wd, RANK_H, 0, NULL, 1, wd_done);
  arts_add_dependence(b, w, 0, DB_MODE_RW);
  if (!await_home_counts(b, 2u, 1u, "P", "WD's request behind rank A's turn")) {
    return;
  }
  (void)edt_on(y_edt, RANK_A, 0, NULL, 0, latch);
  uint64_t cpv[1] = {(uint64_t)b};
  arts_guid_t c = edt_on(c_edt, RANK_A, 1, cpv, 1, latch);
  arts_add_dependence(wd_done, c, 0, DB_MODE_SCALAR);
}
#endif

/* depv: B (RW) */
static void wc(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
               arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  uint64_t *b = storage(&depv[0], "WC");
#ifdef ARTS_RETENTION_PURGE
  /* RC, parked on this rank's read request when the write grant came, was
   * served by it: it runs while this EDT holds the turn. */
  if (!await_flag(&g_rc_ran, "WC",
                  "RC, parked on rank A's read request, did not run while "
                  "rank A's writer held the write turn")) {
    return;
  }
#endif
  if (b != NULL) {
    fill(b, WC_FIRST, SPAN, WC_MARK);
  }
}

/* depv: B (RO).  paramv: B */
static void rc(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
               arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  const uint64_t *b = storage(&depv[0], "RC");
  if (b == NULL) {
    return;
  }
  check_range(b, RC_FIRST, SPAN, S_MARK, "RC", "B");
  check_range(b, WA_FIRST, SPAN, WA_MARK, "RC", "B");
#ifdef ARTS_RETENTION_RETAIN
  /* RC runs under the owner bit the migration brought, counted in its rank's
   * read count as a holder from the DELIVER on. */
  arts_shared_ptr_t h;
  struct arts_db_s *db = pin_db((arts_guid_t)paramv[0], &h, "RC");
  if (db == NULL) {
    return;
  }
  uint64_t s =
      atomic_load_explicit(&db->cache.cache_state, memory_order_acquire);
  if (CACHE_OWNER(s) != 1u || CACHE_RO_CNT(s) == 0u) {
    arts_printf("FAIL: db_read_parked_under_write_turn RC ran on rank %u "
                "without its rank the owner and RC counted a holder "
                "(word=%llx)\n",
                RANK_H, (unsigned long long)s);
    arts_test_fail();
  }
  arts_shared_release(&h);
#else
  atomic_store_explicit(&g_rc_ran, 1, memory_order_release);
  arts_guid_t g = (arts_guid_t)paramv[0];
  arts_shared_ptr_t h;
  struct arts_db_s *db = pin_db(g, &h, "RC");
  if (db == NULL) {
    return;
  }
  /* WC's release has run, and WD is queued behind this rank's turn. */
  long start = now_ms();
  uint64_t s;
  while (CACHE_RW_CNT(s = atomic_load_explicit(&db->cache.cache_state,
                                               memory_order_acquire)) != 0u ||
         atomic_load_explicit(&g_wd_queued, memory_order_acquire) == 0) {
    if (now_ms() - start > WAIT_MS) {
      arts_shared_release(&h);
      arts_printf("FAIL: db_read_parked_under_write_turn RC: WC's release or "
                  "WD's queueing did not come within %ld ms (word=%llx)\n",
                  WAIT_MS, (unsigned long long)s);
      arts_test_fail();
      arts_shutdown();
      return;
    }
    nap();
  }
  if (CACHE_RW_ST(s) != CACHE_ST_GRANT || CACHE_RO_ST(s) != CACHE_ST_REQ ||
      CACHE_RO_CNT(s) != 1u || CACHE_OWED(s) != 0u) {
    arts_printf("FAIL: db_read_parked_under_write_turn RC: once rank %u's "
                "writer released, the write turn is not held by RC alone "
                "with the read request still out (word=%llx)\n",
                RANK_A, (unsigned long long)s);
    arts_test_fail();
  }
  arts_shared_release(&h);
#endif
}

#ifdef ARTS_RETENTION_RETAIN
/* Set once by X (release) after T completed; read by WA (acquire), which
 * runs on X's rank. */
static _Atomic(int) g_t_done;

/* runs on rank A once T completed */
static void x_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_t_done, 1, memory_order_release);
}

/* runs on rank H. paramv: B, latch */
static void t_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t b = (arts_guid_t)paramv[0];
  arts_guid_t latch = (arts_guid_t)paramv[1];
  unsigned int here = arts_get_current_rank();
  /* Each acquire runs inside the call that readies its EDT, and this rank is
   * B's home: rank H's write request reaches the home before its read
   * request, both behind rank A's write turn. */
  arts_guid_t w = edt_on(wc, here, 0, NULL, 1, latch);
  arts_add_dependence(b, w, 0, DB_MODE_RW);
  uint64_t rpv[1] = {(uint64_t)b};
  arts_guid_t r = edt_on(rc, here, 1, rpv, 1, latch);
  arts_add_dependence(b, r, 0, DB_MODE_RO);
}

/* runs on rank A. depv: B (RW) */
static void wa(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
               arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  uint64_t *b = storage(&depv[0], "WA");
  const struct timespec nap1 = {.tv_sec = 0, .tv_nsec = 1000000L};
  long start = now_ms();
  while (atomic_load_explicit(&g_t_done, memory_order_acquire) == 0) {
    if (now_ms() - start > WAIT_MS) {
      arts_printf("FAIL: db_read_parked_under_write_turn the set-up did not "
                  "arrive: T was not reported complete within %ld ms\n",
                  WAIT_MS);
      arts_test_fail();
      arts_shutdown();
      return;
    }
    (void)nanosleep(&nap1, NULL);
  }
  if (b != NULL) {
    fill(b, WA_FIRST, SPAN, WA_MARK);
  }
}

/* runs on rank A. depv: B (RW). paramv: B, latch */
static void w0(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
               arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t b = (arts_guid_t)paramv[0];
  arts_guid_t latch = (arts_guid_t)paramv[1];
  unsigned int here = arts_get_current_rank();
  (void)storage(&depv[0], "W0");
  arts_guid_t a = edt_on(wa, here, 0, NULL, 1, latch);
  /* This call readies WA and runs its acquire: its write of B joins the turn
   * this EDT holds. */
  arts_add_dependence(b, a, 0, DB_MODE_RW);
  arts_guid_t tdone = latch_on(here, 1);
  arts_guid_t x = edt_on(x_edt, here, 0, NULL, 1, latch);
  arts_add_dependence(tdone, x, 0, DB_MODE_SCALAR);
  uint64_t tpv[2] = {(uint64_t)b, (uint64_t)latch};
  (void)edt_on(t_edt, RANK_H, 2, tpv, 0, tdone);
}
#else
/* runs on rank A. paramv: B, latch */
static void t_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t b = (arts_guid_t)paramv[0];
  arts_guid_t latch = (arts_guid_t)paramv[1];
  /* Each acquire runs inside the call that readies its EDT: rank A's write
   * request leaves, then its read request, on which RC parks. */
  arts_guid_t w = edt_on(wc, RANK_A, 0, NULL, 1, latch);
  arts_add_dependence(b, w, 0, DB_MODE_RW);
  uint64_t rpv[1] = {(uint64_t)b};
  arts_guid_t r = edt_on(rc, RANK_A, 1, rpv, 1, latch);
  arts_add_dependence(b, r, 0, DB_MODE_RO);
}

/* runs on rank H, the home, holding its write turn. depv: B (RW).
 * paramv: B, latch */
static void w0(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
               arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t b = (arts_guid_t)paramv[0];
  arts_guid_t latch = (arts_guid_t)paramv[1];
  uint64_t *p = storage(&depv[0], "W0");
  uint64_t tpv[2] = {(uint64_t)b, (uint64_t)latch};
  (void)edt_on(t_edt, RANK_A, 2, tpv, 0, latch);
  /* Rank A's write request and its read request, both behind this turn. */
  if (!await_home_counts(b, 2u, 1u, "W0",
                         "rank A's write and read requests behind rank H's "
                         "turn")) {
    return;
  }
  if (p != NULL) {
    fill(p, WA_FIRST, SPAN, WA_MARK);
  }
}
#endif

/* depv: latch, B (RO). paramv: B */
static void final_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const uint64_t *b = storage(&depv[1], "the final EDT (B)");
  if (b != NULL) {
    check_range(b, RC_FIRST, SPAN, S_MARK, "the final EDT", "B");
    check_range(b, WA_FIRST, SPAN, WA_MARK, "the final EDT", "B");
    check_range(b, WC_FIRST, SPAN, WC_MARK, "the final EDT", "B");
#ifdef ARTS_RETENTION_PURGE
    check_range(b, WD_FIRST, SPAN, WD_MARK, "the final EDT", "B");
#else
    check_range(b, WD_FIRST, SPAN, S_MARK, "the final EDT", "B");
#endif
  }
  arts_db_destroy((arts_guid_t)paramv[0]);
  if (arts_test_status() == 0) {
    arts_printf("PASS: db_read_parked_under_write_turn " RETENTION "\n");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() < 2u || arts_get_current_rank() != RANK_H) {
    arts_printf("FAIL: db_read_parked_under_write_turn needs two ranks, "
                "main on rank %u\n",
                RANK_H);
    arts_test_fail();
    arts_shutdown();
    return;
  }
#ifdef ARTS_RETENTION_RETAIN
  /* WA, WC, X and RC. */
  arts_guid_t latch = latch_on(RANK_H, 4);
#else
  /* T, WC, RC, P (after W0), Y and C (after WD). */
  arts_guid_t latch = latch_on(RANK_H, 6);
#endif
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, B_WORDS * sizeof(uint64_t), ARTS_DB,
                                 ARTS_DB_PROP_NONE, &h);
  if (p == NULL) {
    arts_printf("FAIL: db_read_parked_under_write_turn create of B gave no "
                "storage\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  fill((uint64_t *)p, 0u, B_WORDS, S_MARK);
  arts_db_release(b);
  uint64_t fpv[1] = {(uint64_t)b};
  arts_guid_t fin = edt_on(final_edt, RANK_H, 1, fpv, 2, NULL_GUID);
  arts_add_dependence(latch, fin, 0, DB_MODE_SCALAR);
  arts_add_dependence(b, fin, 1, DB_MODE_RO);
  uint64_t wpv[2] = {(uint64_t)b, (uint64_t)latch};
#ifdef ARTS_RETENTION_RETAIN
  arts_guid_t w = edt_on(w0, RANK_A, 2, wpv, 1, NULL_GUID);
#else
  /* P starts once W0 completed, so after rank H's turn came back. */
  arts_guid_t w0_done = latch_on(RANK_H, 1);
  arts_guid_t w = edt_on(w0, RANK_H, 2, wpv, 1, w0_done);
  arts_guid_t pe = edt_on(p_edt, RANK_H, 2, wpv, 1, latch);
  arts_add_dependence(w0_done, pe, 0, DB_MODE_SCALAR);
#endif
  arts_add_dependence(b, w, 0, DB_MODE_RW);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
